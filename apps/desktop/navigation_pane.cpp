#include "catalog_surface_spec.hpp"
#include "navigation_pane.hpp"
#include "duckdb_navigation_helpers.hpp"
#include "navigation_file_drop.hpp"
#include "navigation_filter_actions.hpp" // NOLINT
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <memory>
#include <sqlite3.h>
#include "components.hpp"
#include "hover_details.hpp"
#include "database_job.hpp"
#include "rename_connection_dialog.hpp"
#include "search_highlights.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/navigation_display.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/query_service.hpp"
#include <QAction>
#include <QCache>
#include <QDrag>
#include <QDropEvent>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QMouseEvent>
#include <QJsonArray>
#include <QLabel>
#include "message_dialog.hpp"
#include <QMimeData>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QStyle>
#include <QTimer>
#include <QTreeWidgetItemIterator>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <map>
#include <tuple>

#include "navigation_pane_roles.hpp"
#include "navigation_inline_actions.hpp"
#include "quesail/expired_password.hpp"
namespace {

bool expandedCatalogPath(const QTreeWidgetItem *item) {
    for (auto *parent = item; parent; parent = parent->parent())
        if (!parent->isExpanded() || parent->isHidden())
            return false;
    return item != nullptr;
}

bool isCountableCatalogFolder(const QString &kind) {
    static const QSet<QString> folders{
        "tables", "views", "materializedViews", "functions", "procedures", "columns",
        "indexes", "foreignKeys", "checks", "constraints", "triggers", "parameters", "sequences", "packages", "partitions", "subpartitions", "partitionFunctions", "partitionSchemes",
        "searchIndexes", "searchAliases", "searchTemplates", "placementPolicies", "resourceGroups",
        "tdStables", "tdChildren", "cnosStreams", "iotdbDevices", "iotdbMeasurements", "hivePartitions", "impalaPartitions",
        "timescaleHypertables", "timescaleAggregates", "streamTables", "streamViews",
        "streamSources", "streamSinks", "neoLabels", "neoTypes", "neoIndexes", "neoConstraints", "nebulaTags", "nebulaEdges",
        "rabbitVhosts", "rabbitQueues", "rabbitExchanges", "kafkaTopics", "kafkaGroups",
        "rocketTopics", "rocketGroups", "vectorDatabases", "vectorCollections", "vectorFields",
        "vectorIndexes", "vectorPartitions", "vectorAliases", "vectorTenants", "vectorPropertyIndexes"
    };
    return folders.contains(kind) || quesail::isExtendedObjectFolderKind(kind);
}

bool isCatalogObjectCollection(const QString &kind) {
    static const QSet<QString> folders{
        "tableGroup", "users", "events", "jobs", "synonyms", "packages", "keys",
        "mongoCollections", "redisKeys", "timescaleChunks", "etcdKeys", "consulKeys", "natsStreams",
        "messageGroup", "firestoreCollections", "couchbaseBuckets", "cosmosDatabases",
        "ravenCollections", "couchdbDatabases", "hbaseTables", "searchIndexes", "searchAliases", "searchTemplates", "dynamoTables", "kylinLogicalViews", "kylinInternalTables",
        "kylinProjectAccess", "kylinUsers", "kylinGroups"
    };
    return isCountableCatalogFolder(kind) || folders.contains(kind);
}

bool isNavigationObject(const QString &kind) {
    static const QSet<QString> fixedEntries{
        "note", "queryLibrary", "querySnippets", "snippetGroup", "redisQuery", "packageSpec", "packageBody",
        "nativeWireInfo", "httpServiceInfo", "etcdStatus", "zooStatus", "rabbitOverview", "rabbitBindings",
        "kafkaBrokers", "rocketBrokers", "rocketQueues", "rocketOffsets"
    };
    return !isCatalogObjectCollection(kind) && !fixedEntries.contains(kind);
}

bool isTranslatableNavigationLabel(const quesail::CatalogNode &node) {
    if (node.kind.isEmpty() || node.kind == QLatin1String("tableGroup") ||
        node.kind == QLatin1String("snippetGroup")) {
        return false;
    }
    if (node.kind == QLatin1String("schema") &&
        node.name == QStringLiteral("默认 Schema")) {
        return true;
    }
    if (isCatalogObjectCollection(node.kind))
        return true;
    static const QSet<QString> systemFolders{
        "note", "queryLibrary", "querySnippets", "favoriteTables",
        "serverAccounts", "scheduledJobs", "tablespaces", "redisQuery",
        "nativeWireInfo", "httpServiceInfo", "etcdStatus", "zooStatus",
        "rabbitOverview", "rabbitBindings", "kafkaBrokers",
        "rocketBrokers", "rocketQueues", "rocketOffsets",
        "types", "statistics", "indexedViews", "extensions",
        "dbLinks", "dblinks", "foreignTables", "dynamicTables",
        "externalTables", "rules", "domains", "exceptions", "collations",
        "ssh_terminal", "ssh_sftp", "ssh_forwards", "ssh_processes", "ssh_monitor",
        "ssh_systemd", "ssh_nginx", "ssh_docker", "ssh_frp",
        "ssh_dns", "ssh_firewall", "ssh_python", "ssh_updates", "ssh_file_search"
    };
    return systemFolders.contains(node.kind);
}

QString catalogCountText(int count, bool truncated) {
    auto text = QString::number(count);
    if (truncated)
        text += '+';
    return text;
}

constexpr int kMinCatalogObjectLimit = 100;
constexpr int kMaxCatalogObjectLimit = 50000;

QString folderLimitKey(const QString &profileId, const quesail::CatalogNode &node) {
    return profileId + QChar(0x1f) + node.kind + QChar(0x1f) +
           node.database + QChar(0x1f) + node.schema + QChar(0x1f) +
           node.object + QChar(0x1f) + node.key;
}

int nextCatalogObjectLimit(int current) {
    constexpr std::array<int, 4> kSteps{1000, 5000, 20000, 50000};
    for (int step : kSteps) {
        if (current < step)
            return step;
    }
    return kMaxCatalogObjectLimit;
}

QString truncationTooltipNotice(int limit) {
    return quesail::trText(QStringLiteral("当前读取上限：%1，列表已截断，可能不完整（右键可提高上限并重新加载）")).arg(limit);
}

QString withTruncationTooltip(QString base, bool truncated, int limit) {
    const QString marker = QStringLiteral("当前读取上限：");
    const int newlineIdx = base.indexOf(QLatin1Char('\n') + marker);
    if (newlineIdx >= 0)
        base.truncate(newlineIdx);
    else if (base.startsWith(marker))
        base.clear();
    if (!truncated)
        return base;
    const QString notice = truncationTooltipNotice(limit);
    return base.isEmpty() ? notice : base + QLatin1Char('\n') + notice;
}

void setNavigationAnnotations(QTreeWidgetItem *item, const QString &count, const QString &comment) {
    if (item->data(0, NavigationCountRole).toString() != count)
        item->setData(0, NavigationCountRole, count);
    if (item->data(0, NavigationCommentRole).toString() != comment)
        item->setData(0, NavigationCommentRole, comment);
    const auto description = count.isEmpty() || comment.isEmpty()
        ? count + comment : count + "  " + comment;
    if (item->data(0, Qt::AccessibleDescriptionRole).toString() != description)
        item->setData(0, Qt::AccessibleDescriptionRole, description);
}

QIcon adaptNavigationIconForTheme(const QIcon &icon,
                                  const quesail::ThemeSpec &spec,
                                  bool cropDatabaseArtwork) {
    if (icon.isNull() || (!spec.isDark && !cropDatabaseArtwork))
        return icon;

    const QSize targetSize = cropDatabaseArtwork ? QSize(128, 128) : QSize(36, 36);
    QPixmap source = icon.pixmap(targetSize);
    if (source.isNull())
        return icon;

    QImage img = source.toImage().convertToFormat(QImage::Format_ARGB32);
    if (cropDatabaseArtwork) {
        QRect bounds;
        for (int y = 0; y < img.height(); ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(img.constScanLine(y));
            for (int x = 0; x < img.width(); ++x) {
                if (qAlpha(row[x]) > 8)
                    bounds |= QRect(x, y, 1, 1);
            }
        }
        if (bounds.isEmpty())
            return icon;
        const QRect crop = bounds.adjusted(-1, -1, 1, 1).intersected(img.rect());
        img = img.copy(crop);
    }

    if (spec.isDark) {
        qint64 lumSum = 0;
        qint64 satSum = 0;
        qint64 pixelCount = 0;
        for (int y = 0; y < img.height(); ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(img.constScanLine(y));
            for (int x = 0; x < img.width(); ++x) {
                const QRgb px = row[x];
                const int a = qAlpha(px);
                if (a <= 20)
                    continue;
                const int r = qRed(px);
                const int g = qGreen(px);
                const int b = qBlue(px);
                lumSum += (299 * r + 587 * g + 114 * b) / 1000;
                satSum += std::max({r, g, b}) - std::min({r, g, b});
                ++pixelCount;
            }
        }
        if (pixelCount > 0) {
            const double avgLum = double(lumSum) / double(pixelCount);
            const double avgSat = double(satSum) / double(pixelCount);
            if (avgLum < 130.0) {
                if (avgSat < 38.0) {
                    const QColor tint(spec.colors.textSecondary);
                    const int tr = tint.red();
                    const int tg = tint.green();
                    const int tb = tint.blue();
                    for (int y = 0; y < img.height(); ++y) {
                        auto *row = reinterpret_cast<QRgb *>(img.scanLine(y));
                        for (int x = 0; x < img.width(); ++x) {
                            const int a = qAlpha(row[x]);
                            if (a == 0)
                                continue;
                            // Preserve subtle shading on dark monochrome glyphs while keeping crisp brightness.
                            const int origLum = (299 * qRed(row[x]) + 587 * qGreen(row[x]) + 114 * qBlue(row[x])) / 1000;
                            const double lift = 0.78 + 0.22 * (double(origLum) / 255.0);
                            row[x] = qRgba(qBound(0, int(tr * lift), 255),
                                           qBound(0, int(tg * lift), 255),
                                           qBound(0, int(tb * lift), 255),
                                           a);
                        }
                    }
                } else {
                    for (int y = 0; y < img.height(); ++y) {
                        auto *row = reinterpret_cast<QRgb *>(img.scanLine(y));
                        for (int x = 0; x < img.width(); ++x) {
                            const QRgb px = row[x];
                            const int a = qAlpha(px);
                            if (a <= 12)
                                continue;
                            const QColor col = QColor::fromRgba(px).toHsl();
                            if (col.lightnessF() < qreal(0.56)) {
                                const qreal boostedL = qreal(0.56) + qreal(0.34) * col.lightnessF();
                                const QColor lifted = QColor::fromHslF(
                                    col.hueF() < qreal(0.0) ? qreal(0.0) : qreal(col.hueF()),
                                    qMax(qreal(0.25), qreal(col.saturationF())),
                                    qBound(qreal(0.0), boostedL, qreal(0.92)),
                                    qreal(col.alphaF())).toRgb();
                                row[x] = lifted.rgba();
                            }
                        }
                    }
                }
            }
        }
    }

    QPixmap out = QPixmap::fromImage(img);
    out.setDevicePixelRatio(source.devicePixelRatio());
    return QIcon(out);
}

QIcon navigationObjectIcon(const QString& kind, bool expandable = false) {
    static const auto icons = [] {
        QHash<QString, QIcon> result;
        const auto add = [&result](const QString& asset, std::initializer_list<const char*> kinds) {
            const QIcon icon(":/navigation-icons/" + asset + ".png");
            for (const auto* value : kinds) result.insert(QString::fromLatin1(value), icon);
        };
        add("database", {"database", "redisDatabase", "vectorDatabase", "vectorDatabases", "externalCatalogDb"});
        add("folder", {"tablespaces", "partitionFunctions", "partitionSchemes", "redisQuery", "connectionGroup", "tableGroup", "favoriteTables", "queryLibrary", "querySnippets", "snippetGroup", "etcdDirectory", "consulPrefix", "placementPolicies", "resourceGroups", "externalCatalogs", "externalCatalog"});
        add("database-inactive", {"inactiveDatabase"});
        add("schema", {"schema"});
        add("type", {"type", "types"});
        add("table", {"table", "tables", "partitions", "subpartitions", "partition", "subpartition", "dynamoTable", "dynamoTables", "hbaseTable", "hbaseTables", "couchdbDatabase", "mongoCollection", "mongoCollections", "tdChildren", "tdStables", "cnosStreams", "cnosStream", "vectorCollection", "vectorCollections", "externalCatalogTable"});
        add("view", {"view", "views", "kylinLogicalViews", "kylinLogicalView"});
        add("materialized-view", {"materializedView", "materializedViews", "kylinInternalTables", "kylinInternalTable"});
        add("procedure", {"procedure", "procedures"});
        add("function", {"function", "functions"});
        add("trigger", {"trigger", "triggers"});
        add("event", {"event", "events", "job", "jobs"});
        add("users", {"user", "users", "serverAccounts", "kafkaGroup", "kafkaGroups", "rocketGroup", "rocketGroups",
            "kylinProjectAccess", "kylinAccess", "kylinUser", "kylinUsers", "kylinGroup", "kylinGroups"});
        add("column", {"column", "parameter", "parameters", "vectorField"});
        add("columns", {"columns", "vectorFields"});
        add("key", {"index", "indexes", "keys", "primaryKey", "uniqueKey", "constraints", "partitionFunction", "partitionScheme",
                    "redisKey", "redisKeys", "neoIndex", "neoIndexes", "neoConstraint", "neoConstraints", "vectorIndex", "vectorIndexes",
                    "vectorPropertyIndex", "vectorPropertyIndexes"});
        add("folder", {"vectorPartitions", "vectorPartition"});
        add("users", {"vectorTenants", "vectorTenant"});
        add("link", {"foreignKey", "foreignKeys", "synonym", "synonyms", "nebulaEdge", "nebulaEdges",
                     "neoType", "neoTypes", "rabbitBindings", "vectorAlias", "vectorAliases"});
        add("sequence", {"sequence", "sequences", "rocketQueues", "rocketOffsets"});
        add("network", {"neoLabel", "neoLabels", "nebulaSpace", "nebulaTag", "nebulaTags",
                        "kafkaBrokers", "rocketBrokers", "zooNode", "iotdbDevice", "iotdbDevices", "iotdbTableDevices"});
        add("query", {"querySnippet", "queryLibraryFile"});
        return result;
    }();
    using Icon = quesail::ui::QuickActionIcon;
    if (kind == "tablespace") return quesail::ui::quickActionIcon(Icon::Backup, false);
    if (kind == "check" || kind == "checks") return quesail::ui::quickActionIcon(Icon::Check, false);
    const auto icon = icons.constFind(kind);
    if (icon != icons.cend()) return *icon;
    if (kind == "scheduledJobs") return quesail::ui::quickActionIcon(Icon::Automation, false);
    if (const auto cat = quesail::extendedObjectIconCategory(kind); !cat.isEmpty()) {
        if (cat == "tablespaces") return quesail::ui::quickActionIcon(Icon::Backup, false);
        if (cat == "search") return quesail::ui::quickActionIcon(Icon::Search, false);
        if (cat == "constraint") return quesail::ui::quickActionIcon(Icon::Check, false);
        if (cat == "settings") return quesail::ui::quickActionIcon(Icon::Settings, false);
        const auto ext = icons.constFind(cat);
        if (ext != icons.cend()) return *ext;
    }
    return quesail::ui::objectIcon(kind, expandable);
}

// Keep local snippets and connection tools below catalog rows added by a refresh.
int catalogChildPriority(const QString &parentKind, const QString &kind) {
    const bool connection = parentKind == "connection";
    const bool database = parentKind == "database";
    if (kind == "querySnippets" || kind == "queryLibrary") return database ? 2 : 1;
    if (database && quesail::isExtendedObjectFolderKind(kind)) return 1;
    if (connection && kind == "serverAccounts") return 2;
    if (connection && kind == "scheduledJobs") return 3;
    if (connection && kind == "tablespaces") return 4;
    return 0;
}
int catalogInsertionRow(const QTreeWidgetItem *parent, const quesail::CatalogNode& node = {}) {
    const auto parentKind = parent->data(0, CatalogRole).value<quesail::CatalogNode>().kind;
    const int rank = catalogChildPriority(parentKind, node.kind);
    int row = parent->childCount();
    for (; row > 0; --row) {
        const auto previous = parent->child(row - 1)->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (catalogChildPriority(parentKind, previous.kind) > rank) continue;
        if (node.kind == "redisDatabase" && (previous.kind != "redisDatabase" || previous.database.toInt() > node.database.toInt())) continue;
        break;
    }
    return row;
}


bool isConnectionRow(const QTreeWidgetItem *item) {
    return item && !item->data(0, ProfileRole).toString().isEmpty() &&
           item->data(0, CatalogRole).value<quesail::CatalogNode>().kind ==
               "connection";
}

class NavigationOrderItem final : public QTreeWidgetItem {
  public:
    using QTreeWidgetItem::QTreeWidgetItem;

    bool operator<(const QTreeWidgetItem &other) const override {
        return data(0, NavigationOrderRole).toInt() <
               other.data(0, NavigationOrderRole).toInt();
    }
};

QString catalogItemTooltip(const quesail::CatalogNode &node) {
    const QString quoted = quesail::hasEdgeWhitespace(node.name)
        ? quesail::trText(QStringLiteral("原始名称：%1（含首尾空格）")).arg(quesail::formatEdgeWhitespaceIdentifierLabel(node.name)) : QString{};
    const auto health = quesail::catalogObjectHealth(node);
    const QString summary = health == quesail::CatalogObjectHealth::Normal ? QString{}
        : health == quesail::CatalogObjectHealth::Invalid ? (node.tableProperties.contains(QStringLiteral("invalidReason")) ? quesail::trText(QStringLiteral("对象状态无效")) : quesail::trText(QStringLiteral("对象状态无效，建议重新编译")))
        : quesail::trText(QStringLiteral("对象状态存在告警，建议检查或重新编译"));
    QStringList parts; if (!quoted.isEmpty()) parts << quoted; if (!summary.isEmpty()) parts << summary; if (!node.detail.trimmed().isEmpty()) parts << node.detail;
    return parts.join(QLatin1Char('\n'));
}

bool batchSelectable(const QModelIndex& index) {
    const auto kind = index.data(CatalogRole).value<quesail::CatalogNode>().kind;
    return kind == "table" || quesail::isSourceRelation(kind) || quesail::isRoutineObject(kind) ||
           kind == "trigger" || quesail::isPackageObject(kind) || kind == "index" || kind == "foreignKey";
}

class NavigationTree final : public quesail::ui::ObjectTree {
  public:
    using Reorder = std::function<void(QTreeWidgetItem *source, QTreeWidgetItem *parent, const QTreeWidgetItem *anchor, bool after)>;
    using FileDrop = std::function<bool(QTreeWidgetItem *target, const QStringList &files, bool execute)>;
    NavigationTree(QWidget *parent, std::function<bool()> canReorder, Reorder reorder, FileDrop fileDrop = {})
        : ObjectTree(parent), canReorder_(std::move(canReorder)), reorder_(std::move(reorder)), fileDrop_(std::move(fileDrop)) {
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setDragDropMode(QAbstractItemView::DragDrop);
        setDefaultDropAction(Qt::MoveAction);
        setDropIndicatorShown(false);
    }

  protected:
    void drawBranches(QPainter* painter, const QRect& rect, const QModelIndex& index) const override {
        ObjectTree::drawBranches(painter, rect, index);
        const auto node = index.data(CatalogRole).value<quesail::CatalogNode>();
        if (node.kind != "column") return;
        const int side = qMin(indentation() - 3, rect.height() - 2);
        if (side <= 0) return;
        // Column rows already have an unused branch slot. Keep the label aligned.
        const int inset = (indentation() - side) / 2;
        const int x = layoutDirection() == Qt::RightToLeft ? rect.left() + inset
                                                          : rect.right() + 1 - inset - side;
        static const QIcon columnIcon = navigationObjectIcon("column");
        static const QIcon primaryKeyIcon = navigationObjectIcon("primaryKey");
        const auto themeSpec = quesail::activeThemeSpec();
        const QIcon& rawIcon = node.tableProperties.value("primaryKeyColumn").toBool() ? primaryKeyIcon : columnIcon;
        const QIcon icon = adaptNavigationIconForTheme(rawIcon, themeSpec, false);
        icon.paint(painter, QRect(x, rect.y() + (rect.height() - side) / 2, side, side));
    }

    void selectionChanged(const QItemSelection& selected, const QItemSelection& deselected) override {
        ObjectTree::selectionChanged(selected,deselected);
        if (adjustingSelection_ || !selectionModel()) return;
        const auto rows=selectionModel()->selectedRows(0);
        if (rows.size()<2) return;
        const auto current=currentIndex();
        const auto anchor=rows.contains(current) ? current : rows.front();
        QItemSelection outside;
        for (const auto& row : rows)
            if (row!=anchor && (row.parent()!=anchor.parent() || !batchSelectable(anchor) || !batchSelectable(row)))
                outside.select(row,row);
        if (outside.isEmpty()) return;
        const QScopedValueRollback<bool> guard(adjustingSelection_,true);
        selectionModel()->select(outside,QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
    }

    void mousePressEvent(QMouseEvent* event) override {
        const auto modifiers = event->modifiers();
        if (event->button() == Qt::LeftButton && (modifiers & (Qt::ShiftModifier | Qt::ControlModifier))) {
            const auto selected = selectionModel()->selectedRows(0);
            const auto requested = indexAt(event->pos());
            if (!selected.isEmpty() && requested.isValid() &&
                (requested.parent() != selected.front().parent() ||
                 (requested != selected.front() && (!batchSelectable(requested) || !batchSelectable(selected.front()))))) {
                event->accept();
                return;
            }
        }
        ObjectTree::mousePressEvent(event);
    }

    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::Resize)
            header()->setMinimumSectionSize(
                static_cast<QResizeEvent *>(event)->size().width());
        return ObjectTree::viewportEvent(event);
    }

    QStringList mimeTypes() const override { return {mimeType_}; }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QMimeData *mimeData(const QList<QTreeWidgetItem *> &items) const override {
#else
    QMimeData *mimeData(const QList<QTreeWidgetItem *> items) const override {
#endif
        if (items.size() != 1)
            return nullptr;
        const auto key = dragKey(items.front());
        if (key.isEmpty())
            return nullptr;
        auto *data = new QMimeData;
        data->setData(mimeType_, key);
        return data;
    }

    void startDrag(Qt::DropActions) override {
        auto *source = currentItem();
        if (!source || selectedItems().size() != 1 || !canReorder_())
            return;
        auto *data = mimeData({source});
        if (!data)
            return;
        auto *drag = new QDrag(this);
        drag->setMimeData(data);
        auto preview = visualItemRect(source).intersected(viewport()->rect());
        preview.setWidth(qMin(preview.width(), 240));
        if (!preview.isEmpty()) {
            drag->setPixmap(viewport()->grab(preview));
            drag->setHotSpot({8, preview.height() / 2});
        }
        drag->exec(Qt::MoveAction);
        clearDrop();
    }

    void dragEnterEvent(QDragEnterEvent *event) override {
        if (isOurDrag(event)) setMoveAccepted(event, true);
        else if (fileDrop_ && quesail::ui::extractSupportedNavDropFiles(event->mimeData())) { event->setDropAction(Qt::CopyAction); event->accept(); }
        else setMoveAccepted(event, false);
    }
    void dragMoveEvent(QDragMoveEvent *event) override {
        QStringList files;
        if (!isOurDrag(event) && fileDrop_ && quesail::ui::extractSupportedNavDropFiles(event->mimeData(), &files)) {
            auto *target = itemAt(dropPoint(event));
            const bool ok = fileDrop_(target, files, false);
            dropIntoGroup_ = ok; dropIndex_ = ok && target ? QPersistentModelIndex(indexFromItem(target)) : QPersistentModelIndex{};
            if (ok) { event->setDropAction(Qt::CopyAction); event->accept(); } else event->ignore();
            viewport()->update(); return;
        }
        const auto drop = destination(event);
        auto *marker = drop.anchor;
        dropIntoGroup_ = drop.parent && !marker && drop.parent != invisibleRootItem();
        if (dropIntoGroup_) marker = drop.parent;
        if (drop.parent && !marker) {
            for (int i = topLevelItemCount() - 1; i >= 0; --i)
                if (!topLevelItem(i)->isHidden()) { marker = topLevelItem(i); break; }
        }
        dropIndex_ = marker ? QPersistentModelIndex(indexFromItem(marker)) : QPersistentModelIndex{};
        dropAfter_ = drop.after || !drop.anchor;
        const auto y = dropPoint(event).y();
        if (isOurDrag(event) && hasAutoScroll() && (y < autoScrollMargin() || y >= viewport()->height() - autoScrollMargin())) startAutoScroll(); else stopAutoScroll();
        setMoveAccepted(event, drop.parent); viewport()->update();
    }
    void dragLeaveEvent(QDragLeaveEvent *event) override { clearDrop(); ObjectTree::dragLeaveEvent(event); }
    void dropEvent(QDropEvent *event) override {
        QStringList files;
        if (!isOurDrag(event) && fileDrop_ && quesail::ui::extractSupportedNavDropFiles(event->mimeData(), &files)) {
            auto *target = itemAt(dropPoint(event)); clearDrop();
            if (fileDrop_(target, files, true)) { event->setDropAction(Qt::CopyAction); event->accept(); } else event->ignore();
            return;
        }
        const auto drop = destination(event); clearDrop(); setMoveAccepted(event, drop.parent);
        if (drop.parent) reorder_(currentItem(), drop.parent, drop.anchor, drop.after);
    }

    void paintEvent(QPaintEvent *event) override {
        ObjectTree::paintEvent(event);
        if (!dropIndex_.isValid())
            return;
        auto *item = itemFromIndex(dropIndex_);
        QPainter painter(viewport());
        const auto highlight = palette().highlight().color();
        painter.setPen(QPen(highlight, 2));
        if (dropIntoGroup_) {
            auto highlightFill = highlight;
            highlightFill.setAlpha(42);
            painter.setBrush(highlightFill);
            painter.drawRect(visualItemRect(item).adjusted(1, 1, -2, -2));
            return;
        }
        const int left = visualItemRect(item).left();
        // The insertion line goes below the expanded row and its visible
        // children.
        while (dropAfter_ && item->isExpanded() && item->childCount()) {
            int last = item->childCount() - 1;
            while (last >= 0 && item->child(last)->isHidden())
                --last;
            if (last < 0)
                break;
            item = item->child(last);
        }
        const auto row = visualItemRect(item);
        const int y = qBound(1, dropAfter_ ? row.bottom() : row.top(),
                             viewport()->height() - 1);
        painter.drawLine(qMax(0, left), y, viewport()->width() - 1, y);
    }

  private:
    struct Destination {
        QTreeWidgetItem *parent = nullptr;
        QTreeWidgetItem *anchor = nullptr;
        bool after = false;
    };
    static constexpr auto mimeType_ = "application/x-quesail-navigation-row";
    const QByteArray dragPrefix_ = QUuid::createUuid().toByteArray();
    std::function<bool()> canReorder_;
    Reorder reorder_;
    FileDrop fileDrop_;
    QPersistentModelIndex dropIndex_;
    bool dropAfter_ = false;
    bool dropIntoGroup_ = false;
    bool adjustingSelection_ = false;

    QByteArray dragKey(const QTreeWidgetItem *item) const {
        if (NavigationPane::isConnectionGroup(item))
            return dragPrefix_ + 'g' +
                   item->data(0, GroupRole).toString().toUtf8();
        if (isConnectionRow(item))
            return dragPrefix_ + 'c' +
                   item->data(0, ProfileRole).toString().toUtf8();
        return {};
    }

    bool isOurDrag(const QDropEvent *event) const {
        const auto key = dragKey(currentItem());
        return !key.isEmpty() && canReorder_() &&
               (event->possibleActions() & Qt::MoveAction) &&
               event->mimeData()->data(mimeType_) == key;
    }

    static QPoint dropPoint(const QDropEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        return event->position().toPoint();
#else
        return event->pos();
#endif
    }

    Destination destination(const QDropEvent *event) const {
        if (!isOurDrag(event))
            return {};
        const auto pos = dropPoint(event);
        const auto *source = currentItem();
        auto *target = itemAt(pos);
        const bool targetGroup = NavigationPane::isConnectionGroup(target);
        auto *root = invisibleRootItem();
        if (target == source)
            return {};
        if (NavigationPane::isConnectionGroup(source)) {
            if (targetGroup)
                return {root, target,
                        pos.y() > visualItemRect(target).center().y()};
            return {};
        }
        if (targetGroup)
            return {target};
        if (isConnectionRow(target))
            return {target->parent() ? target->parent() : root, target,
                    pos.y() > visualItemRect(target).center().y()};
        if (!target && viewport()->rect().contains(pos))
            return {root};
        return {};
    }

    static void setMoveAccepted(QDropEvent *event, bool accepted) {
        if (accepted) {
            event->setDropAction(Qt::MoveAction);
            event->accept();
        } else {
            event->ignore();
        }
    }

    void clearDrop() {
        stopAutoScroll();
        dropIndex_ = QPersistentModelIndex{};
        viewport()->update();
    }
};

class NavigationIconDelegate final : public quesail::ui::EnlargedItemIconDelegate {
  public:
    explicit NavigationIconDelegate(QObject *parent = nullptr, quesail::ui::NavigationInlineCloseController *inlineClose = nullptr)
        : quesail::ui::EnlargedItemIconDelegate(parent), inlineClose_(inlineClose) {}
  protected:
    QRect artworkRect(const QRect& decoration) const override { return decoration; }
    int targetIconTextGap() const override { return 6; }

    void paintItemContents(QPainter *painter, const QStyle &style,
                           const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (quesail::ui::paintSearchHighlights(painter, style, option,
                index.data(quesail::ui::searchHighlightRole).toList()))
            return;
        const auto count = index.data(NavigationCountRole).toString();
        const auto comment = index.data(NavigationCommentRole).toString();
        const bool showCloseBtn = inlineClose_ && inlineClose_->shouldShowButton(option, index);
        if (count.isEmpty() && comment.isEmpty() && !showCloseBtn) { EnlargedItemIconDelegate::paintItemContents(painter, style, option, index); return; }
        const auto *view = qobject_cast<const QAbstractItemView *>(option.widget);
        const QRect btnRect = showCloseBtn ? quesail::ui::inlineCloseButtonRect(view, option.rect, option.direction) : QRect{};
        const QRect contentClip = showCloseBtn ? ((option.direction == Qt::RightToLeft) ? option.rect.adjusted(btnRect.width() + 8, 0, 0, 0) : option.rect.adjusted(0, 0, -(btnRect.width() + 8), 0)) : QRect{};
        auto name = option;
        const auto rawName = displayText(index.data(Qt::DisplayRole), option.locale);
        const auto node = index.data(CatalogRole).value<quesail::CatalogNode>();
        name.text = (quesail::currentUiLanguage() != quesail::UiLanguage::ZhCn && isTranslatableNavigationLabel(node)) ? quesail::trText(rawName) : rawName;
        if (showCloseBtn) { painter->save(); painter->setClipRect(contentClip, Qt::IntersectClip); }
        EnlargedItemIconDelegate::paintItemContents(painter, style, name, index);
        quesail::ui::paintNavigationItemAnnotations(painter, style, option, index, name.text, count, comment, contentClip);
        if (showCloseBtn) { painter->restore(); quesail::ui::paintInlineCloseButton(painter, option, index, inlineClose_->isButtonHovered(index), inlineClose_->isButtonPressed(index)); }
    }

    QIcon artworkForPainting(const QStyleOptionViewItem &option,
                             const QModelIndex &index) const override {
        if (option.icon.isNull())
            return option.icon;
        const auto themeSpec = quesail::activeThemeSpec();
        const bool isDb = index.data(DatabaseArtworkRole).toBool();
        const auto node = index.data(CatalogRole).value<quesail::CatalogNode>();
        const auto health = quesail::catalogObjectHealth(node);
        if (!isDb && !themeSpec.isDark && health == quesail::CatalogObjectHealth::Normal)
            return option.icon;

        const QString cacheKey = QStringLiteral("%1:%2:%3:%4:%5")
                                     .arg(option.icon.cacheKey())
                                     .arg(isDb ? 1 : 0)
                                     .arg(themeSpec.isDark ? 1 : 0)
                                     .arg(themeSpec.id)
                                     .arg(static_cast<int>(health));
        if (const auto *adapted = databaseArtwork_.object(cacheKey))
            return *adapted;

        QIcon result = (isDb || themeSpec.isDark)
            ? adaptNavigationIconForTheme(option.icon, themeSpec, isDb)
            : option.icon;
        if (health != quesail::CatalogObjectHealth::Normal)
            result = quesail::ui::decorateIconWithHealthBadge(result, health, themeSpec);
        databaseArtwork_.insert(cacheKey, new QIcon(result));
        return result;
    }

    void initStyleOption(QStyleOptionViewItem *option,
                         const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        const auto node = index.data(CatalogRole).value<quesail::CatalogNode>();
        if (quesail::currentUiLanguage() != quesail::UiLanguage::ZhCn &&
            isTranslatableNavigationLabel(node)) {
            option->text = quesail::trText(option->text);
        }
        const auto annotations = index.data(Qt::AccessibleDescriptionRole).toString();
        if (!annotations.isEmpty())
            option->text += "  " + annotations;
        if (!index.data(MutedIconRole).toBool() || option->icon.isNull())
            return;

        if (node.kind == "database") {
            option->icon = navigationObjectIcon("inactiveDatabase");
            return;
        }

        const auto key = option->icon.cacheKey();
        if (const auto *muted = mutedIcons_.object(key)) {
            option->icon = *muted;
            return;
        }

        // Composite the original artwork over the row background at half
        // opacity.
        const auto source =
            option->icon.pixmap(option->icon.availableSizes().value(0));
        if (source.isNull())
            return;
        QPixmap muted(source.size());
        muted.setDevicePixelRatio(source.devicePixelRatio());
        muted.fill(Qt::transparent);
        {
            QPainter painter(&muted);
            painter.setOpacity(0.5);
            painter.drawPixmap(0, 0, source);
        }
        option->icon = QIcon(muted);
        mutedIcons_.insert(key, new QIcon(option->icon));
    }

  private:
    mutable QCache<qint64, QIcon> mutedIcons_;
    mutable QCache<QString, QIcon> databaseArtwork_;
    quesail::ui::NavigationInlineCloseController *inlineClose_ = nullptr;
};

template <class Entry>
bool reorderEntries(QVector<Entry> &entries, const QString &id,
                    const QString &targetId, bool after) {
    const auto from =
        std::find_if(entries.begin(), entries.end(),
                     [&](const auto &entry) { return entry.id == id; });
    const auto target =
        std::find_if(entries.begin(), entries.end(),
                     [&](const auto &entry) { return entry.id == targetId; });
    if (from == entries.end() || target == entries.end() || from == target)
        return false;
    const auto to = target + (after ? 1 : 0);
    if (from == to || from + 1 == to)
        return false;
    if (from < to)
        std::rotate(from, from + 1, to);
    else
        std::rotate(to, from, from + 1);
    return true;
}
} // namespace

NavigationPane::NavigationPane(quesail::QueryService &service,
                               QVector<quesail::ConnectionProfile> &profiles,
                               const quesail::ProfileStore &profileStore,
                               QString metadataPath,
                               QJsonObject &tableSettings,
                               SaveTableSettings saveTableSettings,
                               CredentialPrompt prompt, QWidget *parent)
    : QWidget(parent), service_(service), profiles_(profiles),
      profileStore_(profileStore), prompt_(std::move(prompt)),
      tree_(new NavigationTree(
          this, [this] { return !service_.busy() && !dialogOpen_ && !menuOpen_; },
          [this](auto *source, auto *parent, const auto *anchor, bool after) { reorderNavigation(source, parent, anchor, after); },
          [this](QTreeWidgetItem *target, const QStringList &files, bool exec) {
              if (!target) return false;
              const auto node = target->data(0, CatalogRole).value<quesail::CatalogNode>();
              const QString id = target->data(0, ProfileRole).toString();
              return quesail::ui::handleNavTreeFileDrop(this, profiles_, id, node, files, exec,
                  [this](const QString &pid, const quesail::CatalogNode &n, const QStringList &sqls) { QTimer::singleShot(0, this, [this, pid, n, sqls] { emit sqlFilesDropped(pid, n, sqls); }); },
                  [this](const quesail::ConnectionProfile &p, const quesail::CatalogNode &n, const QStringList &fs) { QTimer::singleShot(0, this, [this, p, n, fs, pid = p.id] { openDuckDbDropFileDialog(this, p, n, fs, [this, pid] { queueRefresh(pid); }); }); });
          })),
      search_(new quesail::ui::TextInput(this)),
      metadataPath_(std::move(metadataPath)), cachedResults_(new QWidget(this)),
      cachedResultsTitle_(new QLabel("正在搜索元数据缓存…", cachedResults_)),
      cachedTree_(new quesail::ui::ObjectTree(cachedResults_)),
      tableSettings_(tableSettings),
      saveTableSettings_(std::move(saveTableSettings)) {
    setObjectName("navigationPane");
    setMinimumWidth(210);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    tree_->setObjectName("connectionTree");
    tree_->setHeaderHidden(true);
    inlineCloseController_ = new quesail::ui::NavigationInlineCloseController(tree_, this);
    connect(inlineCloseController_, &quesail::ui::NavigationInlineCloseController::closeConnectionRequested, this, &NavigationPane::closeConnectionRequested);
    connect(inlineCloseController_, &quesail::ui::NavigationInlineCloseController::closeGroupRequested, this, &NavigationPane::closeGroupConnectionsRequested);
    tree_->setItemDelegate(new NavigationIconDelegate(tree_, inlineCloseController_));
    tree_->setIndentation(16);
    tree_->setUniformRowHeights(true);
    tree_->setExpandsOnDoubleClick(false);
    tree_->setTextElideMode(Qt::ElideNone);
    tree_->header()->setStretchLastSection(false);
    quesail::ui::installSampledTreeColumnWidth(tree_, 0);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(tree_, 1);
    using HoverDetails = quesail::ui::HoverDetails;
    auto* navigationDetails = new HoverDetails(*tree_->viewport(), HoverDetails::Placement::FollowCursor,
        [this](const QPoint& point) -> HoverDetails::Content {
            auto* item = tree_->itemAt(point);
            if (!item) return {};
            const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
            const bool connection = node.kind == "connection";
            const bool schema = node.kind == "schema";
            if (!connection && !schema && node.kind != "database") return {};
            const auto id = item->data(0, ProfileRole).toString();
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&id](const auto& entry) { return entry.id == id; });
            if (profile == profiles_.cend()) return {};

            auto anchor = tree_->visualItemRect(item);
            anchor.setLeft(0);
            anchor.setRight(tree_->viewport()->width() - 1);
            if (!connection) {
                const QString status = namespaceOpen(item) ? "已打开" : "已关闭";
                HoverDetails::Content content{anchor, item->icon(0), item->text(0),
                    {{"类型", schema ? "Schema" : "数据库"}, {"连接", profile->name, quesail::ui::databaseIcon(profile->driver)}, {"状态", status}}};
                if (schema && !node.database.isEmpty())
                    content.rows.insert(2, {"数据库", node.database});
                const auto detail = item->toolTip(0);
                if (!detail.isEmpty() && detail != status)
                    content.rows.push_back({"详情", detail});
                return content;
            }
            HoverDetails::Content content{anchor, quesail::ui::databaseIcon(profile->driver),
                                          profile->name, {}};
            auto& rows = content.rows;
            rows.push_back({"类型", quesail::databaseKindName(profile->driver)});
            if (profile->driver == quesail::DatabaseKind::OceanBase ||
                profile->driver == quesail::DatabaseKind::OceanBaseOracle)
                rows.push_back({"租户兼容模式", profile->driver == quesail::DatabaseKind::OceanBaseOracle
                    ? "Oracle 兼容" : "MySQL 兼容"});
            rows.push_back({"状态", service_.isConnected(id) ? "已打开" : "已关闭"});
            const bool file = quesail::isFileDatabase(profile->driver) || profile->h2File;
            if (!file && !profile->host.isEmpty()) {
                rows.push_back({"主机", profile->host});
                if (profile->port > 0) rows.push_back({"端口", QString::number(profile->port)});
            }
            if (!profile->database.isEmpty())
                rows.push_back({file ? "文件" : "数据库", profile->database});
            if (!profile->user.isEmpty()) rows.push_back({"用户名", profile->user});
            if (!profile->serverVersion.isEmpty()) rows.push_back({"服务端版本", profile->serverVersion});
            return content;
        });
    for (auto* bar : {tree_->verticalScrollBar(), tree_->horizontalScrollBar()})
        connect(bar, &QScrollBar::valueChanged, navigationDetails, &QWidget::hide);
    connect(tree_->model(), &QAbstractItemModel::rowsRemoved, navigationDetails, &QWidget::hide);
    connect(tree_->model(), &QAbstractItemModel::modelReset, navigationDetails, &QWidget::hide);
    connect(tree_, &QTreeWidget::itemCollapsed, navigationDetails, &QWidget::hide);


    auto *cachedLayout = new QVBoxLayout(cachedResults_);
    cachedLayout->setContentsMargins(0, 0, 0, 0);
    cachedLayout->setSpacing(4);
    cachedResultsTitle_->setObjectName("cachedNavigationResultsTitle");
    cachedResultsTitle_->setContentsMargins(6, 4, 6, 2);
    cachedLayout->addWidget(cachedResultsTitle_);
    cachedTree_->setObjectName("cachedNavigationResults");
    cachedTree_->setHeaderHidden(true);
    cachedTree_->setUniformRowHeights(true);
    cachedTree_->setIndentation(16);
    cachedTree_->setItemDelegate(new NavigationIconDelegate(cachedTree_));
    cachedTree_->setExpandsOnDoubleClick(false);
    cachedLayout->addWidget(cachedTree_, 1);
    layout->addWidget(cachedResults_, 1);
    cachedResults_->hide();

    cachedSearchDelay_.setSingleShot(true);
    cachedSearchDelay_.setInterval(150);
    connect(&cachedSearchDelay_, &QTimer::timeout, this,
            &NavigationPane::searchCachedObjects);
    connect(&service_, &quesail::QueryService::metadataCompleted, this,
            [this](const QString &, const quesail::MetadataResult &result) {
                if (!search_->text().trimmed().isEmpty() && result.snapshot &&
                    !result.fromDisk && !result.superseded)
                    scheduleCachedSearch();
            });
    connect(&service_, &quesail::QueryService::catalogCountsCompleted, this,
            &NavigationPane::applyPrefetchedCounts);
    connect(&service_, &quesail::QueryService::metadataInvalidated, this,
            [this](const QString &profile, const QString &) { invalidatePrefetchedCounts(profile); });
    connect(&service_, &quesail::QueryService::catalogCompleted, this,
            [this](const QString &request, const quesail::CatalogResult &result) {
                if (request == catalogRequest_ && !catalogRequest_.isEmpty())
                    applyCatalogResult(request, result);
                else
                    scheduleRefresh();
            });
    connect(cachedTree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item) {
                cachedTree_->afterDoubleClick(item, [this](QTreeWidgetItem *hit) {
                    locateCachedItem(hit);
                });
            });

    searchBar_ = new QFrame(this);
    searchBar_->setObjectName("navigationSearchBar");
    searchBar_->setProperty("unifiedSearchBox", true);
    auto *searchBoxLayout = new QHBoxLayout(searchBar_);
    searchBoxLayout->setContentsMargins(2, 1, 2, 1);
    searchBoxLayout->setSpacing(2);

    search_->setParent(searchBar_);
    search_->setObjectName("connectionSearch");
    search_->setMinimumWidth(60);
    search_->setPlaceholderText("搜索对象");
    search_->setToolTip("搜索所有连接的本地元数据缓存，支持右侧切换包含、精确、模糊、正则、通配符等匹配规则、仅当前库范围及对象类型过滤");
    search_->setClearButtonEnabled(true);
    search_->addAction(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
                       QLineEdit::LeadingPosition);
    search_->installEventFilter(this);
    searchBoxLayout->addWidget(search_, 1);

    searchOptionsBtn_ = new quesail::ui::Button({}, "navSearchOptions", searchBar_);
    searchOptionsBtn_->setProperty("i18nSkip", true);
    searchOptionsBtn_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    searchOptionsBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Filter, false));
    searchOptionsBtn_->setIconSize(QSize(14, 14));
    searchOptionsBtn_->setCursor(Qt::PointingHandCursor);
    auto *optionsMenu = new quesail::ui::ToolbarMenu(searchOptionsBtn_, Qt::AlignRight);
    optionsMenu->setObjectName("navSearchOptionsMenu");
    optionsMenu->setStayOpenOnTrigger(true);
    optionsMenu->setMinimumWidth(132);
    const auto syncOptionsMenuFont = [optionsMenu] {
        QFont compactFont = optionsMenu->font();
        compactFont.setPixelSize(qMax(10, quesail::ui::currentUiFontSizePx() - 1));
        optionsMenu->setFont(compactFont);
    };
    syncOptionsMenuFont();

    optModeExact_ = optionsMenu->addAction("精确匹配");
    optModeExact_->setObjectName("navSearchModeExact");
    optModeExact_->setCheckable(true);
    optModeExact_->setToolTip("仅精确匹配完整对象名称");

    optModeFuzzy_ = optionsMenu->addAction("模糊匹配（子序列）");
    optModeFuzzy_->setObjectName("navSearchModeFuzzy");
    optModeFuzzy_->setCheckable(true);
    optModeFuzzy_->setToolTip("按字符顺序跳字匹配，例如 tst 匹配 tesat");

    optModeRegex_ = optionsMenu->addAction("正则匹配");
    optModeRegex_->setObjectName("navSearchModeRegex");
    optModeRegex_->setCheckable(true);
    optModeRegex_->setToolTip("使用正则表达式匹配对象名称");

    optModeWildcard_ = optionsMenu->addAction("通配符匹配");
    optModeWildcard_->setObjectName("navSearchModeWildcard");
    optModeWildcard_->setCheckable(true);
    optModeWildcard_->setToolTip("支持 * ? 通配符与 !排除，逗号分隔多条件");

    optCaseSensitive_ = optionsMenu->addAction("区分大小写");
    optCaseSensitive_->setObjectName("navSearchCaseSensitive");
    optCaseSensitive_->setCheckable(true);
    optCaseSensitive_->setToolTip("严格区分字母大小写");

    optionsMenu->addSeparator();

    optCurrentScope_ = optionsMenu->addAction("仅当前库");
    optCurrentScope_->setObjectName("navSearchCurrentScope");
    optCurrentScope_->setCheckable(true);
    optCurrentScope_->setToolTip("仅搜索当前导航树选中连接或数据库下的对象");

    optionsMenu->addSeparator();

    optTypeConnection_ = optionsMenu->addAction("连接");
    optTypeConnection_->setObjectName("navSearchTypeConnection");
    optTypeConnection_->setCheckable(true);
    optTypeConnection_->setToolTip("仅搜索连接");

    optTypeDatabaseSchema_ = optionsMenu->addAction("数据库/模式");
    optTypeDatabaseSchema_->setObjectName("navSearchTypeDatabaseSchema");
    optTypeDatabaseSchema_->setCheckable(true);
    optTypeDatabaseSchema_->setToolTip("仅搜索数据库与 Schema");

    optTypeTable_ = optionsMenu->addAction("表");
    optTypeTable_->setObjectName("navSearchTypeTable");
    optTypeTable_->setCheckable(true);
    optTypeTable_->setToolTip("仅搜索表及集合类对象");

    optTypeView_ = optionsMenu->addAction("视图/物化视图");
    optTypeView_->setObjectName("navSearchTypeView");
    optTypeView_->setCheckable(true);
    optTypeView_->setToolTip("仅搜索视图与物化视图");

    optTypeRoutine_ = optionsMenu->addAction("函数/存储过程");
    optTypeRoutine_->setObjectName("navSearchTypeRoutine");
    optTypeRoutine_->setCheckable(true);
    optTypeRoutine_->setToolTip("仅搜索函数、存储过程与包");

    optTypeTrigger_ = optionsMenu->addAction("触发器");
    optTypeTrigger_->setObjectName("navSearchTypeTrigger");
    optTypeTrigger_->setCheckable(true);
    optTypeTrigger_->setToolTip("仅搜索触发器");

    optTypeQuery_ = optionsMenu->addAction("查询");
    optTypeQuery_->setObjectName("navSearchTypeQuery");
    optTypeQuery_->setCheckable(true);
    optTypeQuery_->setToolTip("仅搜索已保存的查询与查询片段");

    optionsMenu->addSeparator();

    optClearAll_ = quesail::ui::addIconAction(*optionsMenu, quesail::ui::QuickActionIcon::Erase, "清除筛选选项");
    optClearAll_->setObjectName("navSearchClearOptions");
    optClearAll_->setEnabled(false);

    connect(searchOptionsBtn_, &QToolButton::clicked, this, [optionsMenu, syncOptionsMenuFont] {
        syncOptionsMenuFont();
        optionsMenu->togglePopup();
    });
    searchBoxLayout->addWidget(searchOptionsBtn_);

    auto *searchRow = new QHBoxLayout;
    searchRow->setContentsMargins(4, 3, 4, 4);
    searchRow->setSpacing(4);
    searchRow->addWidget(searchBar_, 1);
    auto *navQuickBtns = new QHBoxLayout;
    navQuickBtns->setContentsMargins(0, 0, 0, 0);
    navQuickBtns->setSpacing(1);
    auto *collapse = new quesail::ui::Button({}, "collapseNavigation", quesail::ui::QuickActionIcon::Fold, this);
    collapse->setToolButtonStyle(Qt::ToolButtonIconOnly);
    collapse->setAccessibleName("收起");
    collapse->setToolTip("折叠全部导航节点");
    closeAllConnectionsBtn_ = new quesail::ui::Button({}, "closeAllConnectionsButton", quesail::ui::QuickActionIcon::Disconnect, this);
    closeAllConnectionsBtn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    closeAllConnectionsBtn_->setToolTip("关闭全部连接");
    closeAllConnectionsBtn_->setEnabled(false);
    connect(closeAllConnectionsBtn_, &QToolButton::clicked, this, &NavigationPane::closeAllConnectionsRequested);
    navQuickBtns->addWidget(closeAllConnectionsBtn_);
    navQuickBtns->addWidget(collapse);
    searchRow->addLayout(navQuickBtns);
    layout->addLayout(searchRow);
    updateSearchOptionsUi();

    const std::array<QAction *, 4> modeActions{optModeExact_, optModeFuzzy_, optModeRegex_, optModeWildcard_};
    for (QAction *modeAction : modeActions) {
        connect(modeAction, &QAction::toggled, this, [this, modeActions, modeAction](bool checked) {
            if (checked) {
                for (QAction *other : modeActions) {
                    if (other != modeAction && other->isChecked()) {
                        const QSignalBlocker blocker(other);
                        other->setChecked(false);
                    }
                }
            }
            updateSearchOptionsUi();
            if (!search_->text().trimmed().isEmpty())
                scheduleCachedSearch();
        });
    }
    const std::array<QAction *, 9> independentActions{
        optCurrentScope_, optCaseSensitive_,
        optTypeConnection_, optTypeDatabaseSchema_, optTypeTable_,
        optTypeView_, optTypeRoutine_, optTypeTrigger_, optTypeQuery_
    };
    for (QAction *independentAction : independentActions) {
        connect(independentAction, &QAction::toggled, this, [this] {
            updateSearchOptionsUi();
            if (!search_->text().trimmed().isEmpty())
                scheduleCachedSearch();
        });
    }
    connect(optClearAll_, &QAction::triggered, this, [this] {
        for (QAction *action : {optModeExact_, optModeFuzzy_, optModeRegex_, optModeWildcard_,
                                optCurrentScope_, optCaseSensitive_,
                                optTypeConnection_, optTypeDatabaseSchema_, optTypeTable_,
                                optTypeView_, optTypeRoutine_, optTypeTrigger_, optTypeQuery_}) {
            if (action && action->isChecked()) {
                const QSignalBlocker blocker(action);
                action->setChecked(false);
            }
        }
        updateSearchOptionsUi();
        if (!search_->text().trimmed().isEmpty())
            scheduleCachedSearch();
    });

    connect(collapse, &QToolButton::clicked, this, [this] {
        if (cachedResults_->isVisible())
            cachedTree_->collapseAll();
        else
            tree_->collapseAll();
    });
    connect(search_, &QLineEdit::textChanged, this, [this] {
        const bool active = !search_->text().trimmed().isEmpty();
        search_->setProperty("filterActive", active);
        searchBar_->setProperty("filterActive", active);
        for (QWidget *target : {static_cast<QWidget *>(search_), static_cast<QWidget *>(searchBar_)}) {
            if (target->style()) {
                target->style()->unpolish(target);
                target->style()->polish(target);
            }
        }
        cachedLocation_.reset();
        scheduleCachedSearch();
    });
    connect(tree_, &QTreeWidget::itemSelectionChanged, this,
            &NavigationPane::selectionChanged);
    connect(tree_, &QTreeWidget::currentItemChanged, this,
            &NavigationPane::cancelFolderNavigation);
    connect(tree_, &QTreeWidget::itemClicked, this, [this] { cachedLocation_.reset(); });
    connect(tree_, &QTreeWidget::itemExpanded, this,
            &NavigationPane::requestLoad);
    connect(tree_, &QTreeWidget::itemCollapsed, this,
            [this](QTreeWidgetItem *item) {
                const auto index = tree_->indexFromItem(item);
                onNavigationItemCollapsedDuringRestore(item);
                if (pendingFolder_ && pendingFolder_->parent == index)
                    cancelFolderNavigation();
                if (countPrefetch_ && !expandedCatalogPath(itemFor(countPrefetch_->parent)))
                    countPrefetch_->stop->store(true);
                if (cachedLocation_) {
                    for (auto *waiting = itemFor(cachedLocation_->waiting); waiting; waiting = waiting->parent())
                        if (waiting == item) {
                            cachedLocation_.reset();
                            break;
                        }
                }
            });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item) {
                tree_->afterDoubleClick(item,
                                        [this](QTreeWidgetItem *activated) {
                                            activate(activated);
                                        });
            });
    connect(tree_, &QWidget::customContextMenuRequested, this,
            [this](const QPoint &point) {
                showContextMenu(tree_->itemAt(point),
                                tree_->viewport()->mapToGlobal(point));
            });
}

void NavigationPane::activate(QTreeWidgetItem *item) {
    if (!item->data(0, GroupRole).toString().isEmpty()) {
        item->setExpanded(!item->isExpanded());
        return;
    }
    const auto data = item->data(0, CatalogRole);
    if (!data.isValid())
        return;
    const auto node = data.value<quesail::CatalogNode>();
    const auto id = item->data(0, ProfileRole).toString();
    const auto p = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &entry) {
        return entry.id == id;
    });
    const auto driver = p != profiles_.cend() ? p->driver : quesail::DatabaseKind::Unknown;
    const bool triggerDesign = p != profiles_.cend() && quesail::supportsSourceDesign(p->driver, "trigger");
    switch (quesail::resolveCatalogActivation(node, driver, triggerDesign)) {
    case quesail::CatalogActivationAction::OpenConnection:
        openConnection(item);
        return;
    case quesail::CatalogActivationAction::OpenInfraNode:
        emit infraNodeRequested(id, node);
        return;
    case quesail::CatalogActivationAction::ExpandAndOpenSsh:
        item->setExpanded(true);
        requestLoad(item);
        emit sshRequested(id);
        return;
    case quesail::CatalogActivationAction::ExpandAndOpenInfraNode:
        item->setExpanded(true);
        requestLoad(item);
        emit infraNodeRequested(id, node);
        return;
    case quesail::CatalogActivationAction::ToggleExpandAndOpenInfraNode: {
        const bool expanding = !item->isExpanded();
        item->setExpanded(expanding);
        if (expanding) requestLoad(item);
        emit infraNodeRequested(id, node);
        return;
    }
    case quesail::CatalogActivationAction::OpenObjects:
        emit objectsRequested(item);
        return;
    case quesail::CatalogActivationAction::ExpandAndOpenObjects:
        item->setExpanded(true);
        emit objectsRequested(item);
        return;
    case quesail::CatalogActivationAction::OpenServerAccounts: emit serverAccountsRequested(id); return;
    case quesail::CatalogActivationAction::OpenScheduledJobs: emit scheduledJobsRequested(id); return;
    case quesail::CatalogActivationAction::OpenTablespaces:
        if (node.expandable) { item->setExpanded(true); requestLoad(item); }
        emit tablespaceRequested(id, node); return;
    case quesail::CatalogActivationAction::OpenEvent:
        emit eventRequested(id, node);
        return;
    case quesail::CatalogActivationAction::PreviewNode:
        emit previewRequested(item);
        return;
    case quesail::CatalogActivationAction::OpenSnippet:
        emit snippetRequested(node.key);
        return;
    case quesail::CatalogActivationAction::OpenQueryLibraryFile:
        emit queryLibraryFileRequested(id, node.database, node.schema, node.key);
        return;
    case quesail::CatalogActivationAction::OpenQueryLibrary:
        emit queryLibraryRequested(id, node.database, node.schema, node.key);
        return;
    case quesail::CatalogActivationAction::OpenSource:
        emit sourceRequested(item);
        return;
    case quesail::CatalogActivationAction::OpenTableChild:
        emit tableChildRequested(item);
        return;
    case quesail::CatalogActivationAction::ToggleExpandAndOpenObjects: {
        const bool expanding = !item->isExpanded();
        if (expanding && (node.kind == "database" || node.kind == "schema") && !openedDatabases_.contains(databaseKey(item)))
            pendingOpenQueryKey_ = databaseKey(item);
        item->setExpanded(expanding);
        if (expanding) emit objectsRequested(item);
        return;
    }
    case quesail::CatalogActivationAction::None:
        return;
    }
}

void NavigationPane::showContextMenu(QTreeWidgetItem *item,
                                     const QPoint &global) {
    if (menuOpen_)
        return;
    menuOpen_ = true;
    const auto menuClosed = qScopeGuard([this] {
        menuOpen_ = false;
        const auto results = std::exchange(deferredResults_, {});
        for (const auto &[request, result] : results)
            applyCatalogResult(request, result);
        if (snippetRefreshPending_) refreshSnippetNodes();
        scheduleRefresh();
    });
    const bool partOfSelection = item && tree_->selectionModel()->isSelected(tree_->indexFromItem(item));
    tree_->setCurrentItem(item, 0, partOfSelection ? QItemSelectionModel::NoUpdate : QItemSelectionModel::ClearAndSelect);
    emit selectionChanged();
    quesail::ui::ContextMenu menu(this);
    menu.setObjectName("nodeContextMenu");
    QVector<quesail::CatalogNode> selected;
    if (partOfSelection) {
        const auto id = item->data(0, ProfileRole).toString();
        auto rows = tree_->selectedItems();
        std::sort(rows.begin(), rows.end(), [this](const auto* a, const auto* b) {
            return tree_->indexFromItem(a).row() < tree_->indexFromItem(b).row();
        });
        for (const auto* row : rows)
            if (!row->isHidden() && row->parent() == item->parent() && row->data(0, ProfileRole).toString() == id)
                selected << row->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (selected.size() > 1 && !id.isEmpty()) emit populateBatchContextMenu(&menu, id, selected);
    }
    if (menu.isEmpty()) emit populateContextMenu(&menu, item);
    if (item && selected.size() <= 1) appendNavigationObjectFilterMenu(*this, menu, item);
    if (item && selected.size() <= 1 && item->data(0, CatalogTruncatedRole).toBool()) {
        auto *targetItem = item;
        const auto itemNode = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if ((itemNode.kind == "tableGroup" || itemNode.kind == "favoriteTables") && item->parent())
            targetItem = item->parent();
        const auto id = targetItem->data(0, ProfileRole).toString();
        const auto targetNode = targetItem->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (!id.isEmpty() && targetNode.expandable) {
            const int currentLimit = effectiveCatalogLimit(id, targetNode);
            const bool canIncrease = currentLimit < kMaxCatalogObjectLimit;
            if (!menu.isEmpty())
                menu.addSeparator();
            auto *raiseAction = menu.addAction(
                QStringLiteral("提高上限并重新加载"), this,
                [this, index = QPersistentModelIndex(tree_->indexFromItem(targetItem)), id, targetNode, currentLimit] {
                    if (!index.isValid() || currentLimit >= kMaxCatalogObjectLimit)
                        return;
                    const int nextLimit = nextCatalogObjectLimit(currentLimit);
                    folderCatalogLimits_.insert(folderLimitKey(id, targetNode), nextLimit);
                    if (auto *resolved = itemFor(index)) {
                        resolved->setExpanded(true);
                        expandCatalog(resolved, true);
                    }
                });
            raiseAction->setObjectName(QStringLiteral("contextRaiseCatalogLimitAndReload"));
            raiseAction->setToolTip(
                canIncrease
                    ? quesail::trText(QStringLiteral("将当前目录上限从 %1 提高至 %2 并重新加载"))
                          .arg(currentLimit)
                          .arg(nextCatalogObjectLimit(currentLimit))
                    : quesail::trText(QStringLiteral("当前目录已达到最大读取上限 %1")).arg(kMaxCatalogObjectLimit));
            raiseAction->setEnabled(canIncrease && !service_.busy() && !dialogOpen_);
        }
    }
    if (!menu.isEmpty())
        menu.execAt(global, tree_, true);
}

void NavigationPane::appendGroupAction(QMenu &menu, quesail::NodeAction action,
                                       QTreeWidgetItem *item) {
    const bool enabled = !service_.busy() && !dialogOpen_;
    using A = quesail::NodeAction;
    using Icon = quesail::ui::QuickActionIcon;
    using quesail::ui::addIconAction;
    using quesail::ui::addIconMenu;
    if (action == A::NewGroup) { menu.addAction("新建分组", this, &NavigationPane::addConnectionGroup)->setEnabled(enabled); menu.addAction("新建本地数据库", this, [this] { emit newLocalDatabaseRequested(); })->setEnabled(enabled); return; }
    if (action == A::DisconnectAll) { auto *act = menu.addAction("关闭全部连接", this, [this] { emit closeAllConnectionsRequested(); }); act->setObjectName("contextCloseAllConnections"); act->setEnabled(enabled && !openConnectionIds().isEmpty()); return; }
    if (!item) return;

    const auto id = item->data(0, ProfileRole).toString();
    const auto groupId = item->data(0, GroupRole).toString();
    const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    switch (action) {
    case A::DisconnectGroup: { auto *act = menu.addAction("关闭组内连接", this, [this, groupId] { emit closeGroupConnectionsRequested(groupId); }); act->setObjectName("contextCloseGroupConnections"); act->setEnabled(enabled && !openConnectionIdsInGroup(groupId).isEmpty()); break; }
    case A::RenameGroup:
        menu.addAction("重命名分组", this,
                       [this, groupId] { renameConnectionGroup(groupId); })
            ->setEnabled(enabled);
        break;
    case A::DeleteGroup:
        menu.addAction("删除分组（保留连接）", this,
                       [this, groupId] { deleteConnectionGroup(groupId); })
            ->setEnabled(enabled);
        break;
    case A::MoveConnection: {
        const auto profile =
            std::find_if(profiles_.cbegin(), profiles_.cend(),
                         [&](const auto &p) { return p.id == id; });
        if (profile == profiles_.cend())
            return;
        auto *manage = menu.addMenu("管理组");
        manage->setEnabled(enabled);
        addIconAction(*manage, Icon::NewFolder, "新建组", this, &NavigationPane::addConnectionGroup);
        auto *move = addIconMenu(*manage, Icon::Folder, "移动到分组");
        for (const auto &group : groups_) {
            auto *target = addIconAction(*move, Icon::Folder, group.name, this,
                                           [this, id, targetId = group.id] {
                                               moveConnection(id, targetId);
                                           });
            target->setCheckable(true);
            target->setChecked(group.id == profile->groupId);
        }
        move->setEnabled(!groups_.isEmpty());
        addIconAction(*manage, Icon::Close, "从组中排除", this,
                        [this, id] { moveConnection(id, {}); })
            ->setEnabled(!profile->groupId.isEmpty());
        break;
    }
    case A::ManageTableGroup: {
        auto *manage = menu.addMenu("管理组");
        manage->setEnabled(enabled);
        addIconAction(*manage, Icon::NewFolder, "新建组", this, [this, id, node] {
            manageTableGroup(id, node, TableGroupAction::Create);
        });
        auto *move = addIconMenu(*manage, Icon::Folder, "添加到组");
        const auto settings =
            tableSettings_.value(tableSettingsKey(id, node)).toObject();
        const auto names = settings["groups"].toArray();
        for (auto name : names) {
            auto label = name.toString();
            addIconAction(*move, Icon::Folder, label, this, [this, id, node, label] {
                manageTableGroup(id, node, TableGroupAction::Assign, label);
            });
        }
        move->setEnabled(node.kind == "table" && !names.isEmpty());
        addIconAction(*manage, Icon::Close, "从组中排除", this,
                        [this, id, node] {
                            manageTableGroup(id, node,
                                             TableGroupAction::Remove);
                        })
            ->setEnabled(node.kind == "table" &&
                         settings["members"].toObject().contains(node.object));
        break;
    }
    case A::RenameTableGroup:
        menu.addAction("重命名组", this,
                       [this, id, node] {
                           manageTableGroup(id, node, TableGroupAction::Rename);
                       })
            ->setEnabled(enabled);
        break;
    case A::DeleteTableGroup:
        menu.addAction("删除组（保留表）", this,
                       [this, id, node] {
                           manageTableGroup(id, node, TableGroupAction::Delete);
                       })
            ->setEnabled(enabled);
        break;
    default:
        break;
    }
}

const QVector<quesail::ConnectionGroup> &
NavigationPane::connectionGroups() const {
    return groups_;
}

void NavigationPane::setConnectionGroups(
    QVector<quesail::ConnectionGroup> groups) {
    groups_ = std::move(groups);
}

bool NavigationPane::isConnectionGroup(const QTreeWidgetItem *item) {
    return item && !item->data(0, GroupRole).toString().isEmpty();
}

bool NavigationPane::isTranslatableNode(const quesail::CatalogNode &node) {
    return isTranslatableNavigationLabel(node);
}

QString NavigationPane::selectedConnectionGroup() const {
    auto *item = currentItem();
    if (!item || !tree_->selectionModel()->isSelected(tree_->indexFromItem(item)))
        return {};
    for (; item; item = item->parent())
        if (isConnectionGroup(item))
            return item->data(0, GroupRole).toString();
    return {};
}

QString NavigationPane::askName(const QString &title, const QString &label,
                                const QString &current) {
    if (service_.busy() || dialogOpen_)
        return {};
    setDialogOpen(true);
    const auto dialogClosed = qScopeGuard([this] { setDialogOpen(false); });
    bool accepted = false;
    const auto name =
        QInputDialog::getText(this, title, label, QLineEdit::Normal, current,
                              &accepted)
            .trimmed();
    return accepted ? name : QString{};
}

bool NavigationPane::saveConnectionLayout(
    QVector<quesail::ConnectionProfile> profiles,
    QVector<quesail::ConnectionGroup> groups) {
    if (!persistConnectionLayout(std::move(profiles), std::move(groups)))
        return false;
    rebuild();
    return true;
}

bool NavigationPane::persistConnectionLayout(
    QVector<quesail::ConnectionProfile> profiles,
    QVector<quesail::ConnectionGroup> groups) {
    quesail::WorkspaceProfiles workspace{std::move(profiles),
                                         std::move(groups)};
    try {
        profileStore_.saveWorkspace(workspace);
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "无法保存", QString::fromUtf8(e.what()));
        return false;
    }
    profiles_ = std::move(workspace.connections);
    groups_ = std::move(workspace.groups);
    emit connectionLayoutSaved();
    return true;
}

void NavigationPane::reorderNavigation(QTreeWidgetItem *source,
                                       QTreeWidgetItem *parent,
                                       const QTreeWidgetItem *anchor,
                                       bool after) {
    auto profiles = profiles_;
    auto groups = groups_;
    auto *oldParent =
        source->parent() ? source->parent() : tree_->invisibleRootItem();
    const bool moved = oldParent != parent;
    bool changed = false;
    if (isConnectionGroup(source)) {
        changed = reorderEntries(groups, source->data(0, GroupRole).toString(),
                                 anchor->data(0, GroupRole).toString(), after);
    } else {
        const auto id = source->data(0, ProfileRole).toString();
        const auto groupId = parent->data(0, GroupRole).toString();
        const auto profile =
            std::find_if(profiles.begin(), profiles.end(),
                         [&](const auto &entry) { return entry.id == id; });
        if (profile == profiles.end())
            return;
        changed = profile->groupId != groupId;
        profile->groupId = groupId;
        if (anchor) {
            changed = reorderEntries(profiles, id,
                                     anchor->data(0, ProfileRole).toString(),
                                     after) ||
                      changed;
        } else {
            const auto last = std::find_if(
                profiles.crbegin(), profiles.crend(), [&](const auto &entry) {
                    return entry.groupId == groupId && entry.id != id;
                });
            if (last != profiles.crend()) {
                const auto lastId = last->id;
                changed = reorderEntries(profiles, id, lastId, true) || changed;
            }
        }
    }
    if (!changed ||
        !persistConnectionLayout(std::move(profiles), std::move(groups)))
        return;

    const QSignalBlocker block(tree_);
    if (moved)
        reparentConnection(source, oldParent, parent);
    // A sort of the affected siblings preserves existing nodes and indexes.
    QHash<QString, int> groupOrder, profileOrder;
    int rank = 0;
    for (const auto &group : groups_)
        groupOrder.insert(group.id, rank++);
    for (const auto &profile : profiles_)
        profileOrder.insert(profile.id, rank++);
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *row = parent->child(i);
        const auto group = row->data(0, GroupRole).toString();
        row->setData(0, NavigationOrderRole,
                     group.isEmpty() ? profileOrder.value(
                                           row->data(0, ProfileRole).toString())
                                     : groupOrder.value(group));
    }
    parent->sortChildren(0, Qt::AscendingOrder);
    if (moved) {
        updateTreePresentation();
        if (!source->isHidden()) {
            tree_->setCurrentItem(source);
            tree_->scrollToItem(source);
        }
        emit selectionChanged();
    }
}

void NavigationPane::reparentConnection(QTreeWidgetItem *source,
                                        QTreeWidgetItem *oldParent,
                                        QTreeWidgetItem *parent) {
    QList<QTreeWidgetItem *> subtree{source}, expanded;
    for (int i = 0; i < subtree.size(); ++i) {
        auto *item = subtree.at(i);
        if (item->isExpanded())
            expanded.append(item);
        for (int child = 0; child < item->childCount(); ++child)
            subtree.append(item->child(child));
    }

    // Reparenting changes the model path. Recover queued work using the same
    // items.
    auto capture = [this](const QList<QPersistentModelIndex> &indexes) {
        QList<QTreeWidgetItem *> items;
        for (const auto &index : indexes)
            if (auto *item = itemFor(index))
                items.append(item);
        return items;
    };
    const auto pendingItems = capture(pendingLoads_);
    const auto refreshItems = capture(refreshItems_);
    auto *folderParent =
        pendingFolder_ ? itemFor(pendingFolder_->parent) : nullptr;

    parent->addChild(oldParent->takeChild(oldParent->indexOfChild(source)));
    for (auto *item : expanded)
        item->setExpanded(true);
    if (parent != tree_->invisibleRootItem())
        parent->setExpanded(true);
    auto restore = [this](const QList<QTreeWidgetItem *> &items) {
        QList<QPersistentModelIndex> indexes;
        for (auto *item : items)
            indexes.append(indexFor(item));
        return indexes;
    };
    pendingLoads_ = restore(pendingItems);
    refreshItems_ = restore(refreshItems);
    if (folderParent)
        pendingFolder_->parent = indexFor(folderParent);
}

void NavigationPane::addConnectionGroup() {
    const auto name = askName("新建连接分组", "分组名称");
    if (name.isEmpty())
        return;
    auto groups = groups_;
    groups.push_back({QUuid::createUuid().toString(QUuid::Id128), name});
    saveConnectionLayout(profiles_, std::move(groups));
}

void NavigationPane::renameSelection() {
    const auto *item = currentItem();
    if (isConnectionGroup(item))
        renameConnectionGroup(item->data(0, GroupRole).toString());
    else if (item &&
             item->data(0, CatalogRole).value<quesail::CatalogNode>().kind ==
                 "connection")
        renameConnection(item->data(0, ProfileRole).toString());
}

void NavigationPane::renameConnectionGroup(const QString &id) {
    const auto group = std::find_if(groups_.cbegin(), groups_.cend(),
                                    [&](const auto &g) { return g.id == id; });
    if (group == groups_.cend())
        return;
    const auto name = askName("重命名", "名称", group->name);
    if (name.isEmpty())
        return;
    auto groups = groups_;
    for (auto &g : groups)
        if (g.id == id)
            g.name = name;
    saveConnectionLayout(profiles_, std::move(groups));
}

void NavigationPane::renameConnection(const QString &id) {
    if (service_.busy() || dialogOpen_) return;
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend()) return;
    QStringList others;
    for (const auto &p : profiles_) if (p.id != id) others.push_back(p.name);
    setDialogOpen(true);
    const auto dialogClosed = qScopeGuard([this] { setDialogOpen(false); });
    RenameConnectionDialog dialog(*profile, others, this);
    if (dialog.exec() != QDialog::Accepted) return;
    const QString name = dialog.connectionName();
    if (name.isEmpty()) return;
    auto profiles = profiles_;
    for (auto &p : profiles) if (p.id == id) p.name = name;
    if (saveConnectionLayout(std::move(profiles), groups_)) emit connectionRenamed(id, name);
}

void NavigationPane::deleteConnectionGroup(const QString &id) {
    if (service_.busy() || dialogOpen_)
        return;
    auto groups = groups_;
    const auto removed =
        std::remove_if(groups.begin(), groups.end(),
                       [&](const auto &g) { return g.id == id; });
    if (removed == groups.end())
        return;
    groups.erase(removed, groups.end());
    auto profiles = profiles_;
    for (auto &p : profiles)
        if (p.groupId == id)
            p.groupId.clear();
    if (saveConnectionLayout(std::move(profiles), std::move(groups)))
        emit statusChanged("分组已删除，连接已移至根目录");
}

void NavigationPane::moveConnection(const QString &id, const QString &groupId) {
    if (service_.busy() || dialogOpen_)
        return;
    auto profiles = profiles_;
    const auto profile =
        std::find_if(profiles.begin(), profiles.end(),
                     [&](const auto &p) { return p.id == id; });
    if (profile == profiles.end() || profile->groupId == groupId)
        return;
    profile->groupId = groupId;
    if (saveConnectionLayout(std::move(profiles), groups_))
        emit statusChanged("连接已移动");
}

QTreeWidgetItem *NavigationPane::currentItem() const {
    return tree_->currentItem();
}

QString NavigationPane::selectedObjectCategory() const {
    static const QStringList categories{"tables", "views", "functions", "procedures", "triggers"};
    for (auto *item = currentItem(); item; item = item->parent()) {
        const auto kind = item->data(0, CatalogRole).value<quesail::CatalogNode>().kind;
        if (categories.contains(kind))
            return kind;
    }
    return {};
}

void NavigationPane::selectItem(QTreeWidgetItem *item, bool reveal) {
    tree_->setCurrentItem(item, 0, QItemSelectionModel::ClearAndSelect);
    if (item && reveal)
        tree_->scrollToItem(item);
}

void NavigationPane::focusTree() { tree_->setFocus(Qt::OtherFocusReason); }

QPersistentModelIndex NavigationPane::indexFor(QTreeWidgetItem *item) const {
    return QPersistentModelIndex(tree_->indexFromItem(item));
}

QTreeWidgetItem *
NavigationPane::itemFor(const QPersistentModelIndex &index) const {
    return index.isValid() ? tree_->itemFromIndex(index) : nullptr;
}

void NavigationPane::setDialogOpen(bool open) {
    dialogOpen_ = open;
    if (!open)
        scheduleRefresh();
}

void NavigationPane::cancelFolderNavigation() { pendingFolder_.reset(); }

QTreeWidgetItem *NavigationPane::connectionItem(const QString &id) const {
    return findCatalogItem(
        id, [](const auto &node) { return node.kind == "connection"; });
}

QTreeWidgetItem *
NavigationPane::findCatalogItem(const QString &id,
                                const NodePredicate &matches) const {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        const auto data = item->data(0, CatalogRole);
        if (item->data(0, ProfileRole).toString() == id && data.isValid() &&
            matches(data.value<quesail::CatalogNode>()))
            return item;
    }
    return nullptr;
}

QVector<quesail::CatalogNode>
NavigationPane::namespaces(const QString &id) const {
    QVector<quesail::CatalogNode> result;
    const auto *connection = connectionItem(id);
    if (!connection)
        return result;
    for (int i = 0; i < connection->childCount(); ++i) {
        const auto *child = connection->child(i);
        if (child->isHidden())
            continue;
        const auto node =
            child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (node.kind == "schema" || node.kind == "nebulaSpace") {
            result << node;
        } else if (node.kind == "database") {
            result << node;
            for (int j = 0; j < child->childCount(); ++j) {
                const auto *schemaItem = child->child(j);
                if (schemaItem->isHidden())
                    continue;
                const auto schema = schemaItem->data(0, CatalogRole).value<quesail::CatalogNode>();
                if (schema.kind == "schema")
                    result << schema;
            }
        }
    }
    return result;
}

bool NavigationPane::namespaceOpen(QTreeWidgetItem *item) const {
    return item && openedDatabases_.contains(databaseKey(item));
}

void NavigationPane::updateConnectionTooltip(
    const quesail::ConnectionProfile &profile) {
    if (auto *item = connectionItem(profile.id))
        item->setToolTip(
            0, profile.name + " · " +
                   quesail::databaseKindName(profile.driver) + " · " +
                   (connectionOpen(profile.id) ? "已打开" : "已关闭") +
                   "\n" + profile.serverVersion + "\n" +
                   (profile.driver == quesail::DatabaseKind::SQLite
                        ? profile.database
                        : profile.host + ":" + QString::number(profile.port)));
}

void NavigationPane::invalidateTable(const QString &id, const quesail::CatalogNode &table, bool refreshExpanded) {
    bool queued = false;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it; const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (item->data(0, ProfileRole).toString() != id || node.database != table.database ||
            node.schema != table.schema || (node.kind != "tables" && node.object != table.object)) continue;
        item->setData(0, LoadedRole, false);
        item->setData(0, PrefetchedCountRole, QVariant{});
        if (refreshExpanded && item->isExpanded() && node.expandable) {
            const QPersistentModelIndex index(tree_->indexFromItem(item));
            if (!refreshItems_.contains(index)) { refreshItems_ << index; queued = true; }
        }
    }
    if (refreshExpanded) { updateTreePresentation(); if (queued) scheduleRefresh(); }
}

void NavigationPane::refreshFolder(const QString &id, const quesail::CatalogNode &context,
                                   const QString &kind, bool onlyExpanded) {
    if(kind=="packages") {
        for(QTreeWidgetItemIterator it(tree_);*it;++it){
            auto* item=*it;const auto node=item->data(0,CatalogRole).value<quesail::CatalogNode>();
            if(item->data(0,ProfileRole).toString()!=id || node.database!=context.database || node.schema!=context.schema ||
               (node.kind!="packages" && !(node.kind=="package" && node.object==context.object)) ||
               (onlyExpanded && !item->isExpanded()))continue;
            const QPersistentModelIndex index(tree_->indexFromItem(item));
            if(!refreshItems_.contains(index))refreshItems_<<index;
        }
        scheduleRefresh();return;
    }
    if(kind=="triggers" && context.kind=="trigger") {
        for(QTreeWidgetItemIterator it(tree_);*it;++it){
            auto* item=*it;const auto node=item->data(0,CatalogRole).value<quesail::CatalogNode>();
            if(item->data(0,ProfileRole).toString()!=id || node.kind!=kind || node.database!=context.database || node.schema!=context.schema || (!item->data(0,LoadedRole).toBool() && !item->isExpanded()) || (onlyExpanded && !item->isExpanded()))continue;
            const QPersistentModelIndex index(tree_->indexFromItem(item)); if(!refreshItems_.contains(index))refreshItems_<<index;
        }
        scheduleRefresh(); return;
    }
    const bool tableScoped = kind == "indexes" || kind == "columns" || kind == "foreignKeys" ||
                             kind == "checks" || kind == "partitions" || kind == "subpartitions";
    auto *item = findCatalogItem(id, [&](const auto &node) {
        return node.kind == kind && node.database == context.database && node.schema == context.schema &&
               (!tableScoped || context.object.isEmpty() || node.object == context.object);
    });
    if (item && (!onlyExpanded || item->isExpanded())) {
        const bool queue = kind=="views" || kind=="tablespaces" || kind=="filegroups" ||
                           kind=="partitions" || kind=="subpartitions" || !refreshItems_.isEmpty() || service_.catalogBusy();
        if (queue) {
            const QPersistentModelIndex index(tree_->indexFromItem(item));
            if(!refreshItems_.contains(index))refreshItems_<<index;
            scheduleRefresh();
        } else expandCatalog(item, true, true);
    }
}

void NavigationPane::rebuild() {
    cachedLocation_.reset();
    countParents_.clear();
    if (countPrefetch_)
        countPrefetch_->stop->store(true);
    const QSignalBlocker blocker(tree_);
    auto *selected = tree_->currentItem();
    const auto selectedId =
        selected ? selected->data(0, ProfileRole).toString() : QString{};
    const auto selectedGroupId =
        selected ? selected->data(0, GroupRole).toString() : QString{};
    QHash<QString, QTreeWidgetItem *> items, groupItems;
    QHash<QString, bool> expandedGroups;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        const auto id = item->data(0, ProfileRole).toString();
        if (!id.isEmpty() &&
            item->data(0, CatalogRole).value<quesail::CatalogNode>().kind ==
                "connection")
            items[id] = item;
        const auto group = item->data(0, GroupRole).toString();
        if (!group.isEmpty())
            expandedGroups[group] = item->isExpanded();
    }
    for (auto *item : items) {
        if (item->parent())
            item->parent()->takeChild(item->parent()->indexOfChild(item));
        else
            tree_->takeTopLevelItem(tree_->indexOfTopLevelItem(item));
    }
    tree_->clear();
    for (const auto &group : groups_) {
        auto *item = new NavigationOrderItem(tree_, {group.name});
        item->setData(0, GroupRole, group.id);
        item->setIcon(0, navigationObjectIcon("connectionGroup"));
        item->setExpanded(expandedGroups.value(group.id, true));
        groupItems[group.id] = item;
    }
    for (const auto &profile : profiles_) {
        auto *parent = groupItems.value(profile.groupId);
        auto *item = items.take(profile.id);
        quesail::CatalogNode node;
        node.name = profile.name;
        node.expandable = !quesail::isCommProtocol(profile.driver);
        if (item) {
            if (parent)
                parent->addChild(item);
            else
                tree_->addTopLevelItem(item);
            item->setText(0, profile.name);
            item->setData(0, CatalogRole, QVariant::fromValue(node));
        } else
            item = addCatalogItem(parent, profile.id, node);
        if (!node.expandable) item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicator);
        item->setIcon(0, quesail::ui::databaseIcon(profile.driver));
        item->setData(0, DatabaseArtworkRole, true);
    }
    qDeleteAll(items);
    if (!selectedId.isEmpty() &&
        std::any_of(profiles_.begin(), profiles_.end(),
                    [&](const auto &p) { return p.id == selectedId; }))
        tree_->setCurrentItem(selected);
    else if (!selectedGroupId.isEmpty())
        tree_->setCurrentItem(groupItems.value(selectedGroupId));
    cancelFolderNavigation();
    updateTreePresentation();
    scheduleCachedSearch();
    emit treeRebuilt();
}
void NavigationPane::clearConnectionCatalog(QTreeWidgetItem *item) {
    const auto id = item->data(0, ProfileRole).toString();
    onNavigationConnectionClearedDuringRestore(id);
    if (cachedLocation_ && cachedLocation_->profileId == id)
        cachedLocation_.reset();
    if (countPrefetch_ && countPrefetch_->parent.data(ProfileRole).toString() == id)
        countPrefetch_->stop->store(true);
    const QSignalBlocker blocker(tree_);
    item->setExpanded(false);
    qDeleteAll(item->takeChildren());
    item->setData(0, LoadedRole, false);
    setNavigationAnnotations(item, {}, {});
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    pendingLoads_.removeAll(index);
    refreshItems_.removeAll(index);
    if (pendingFolder_ && !pendingFolder_->parent.isValid())
        cancelFolderNavigation();
    item->setData(0, RequestRole, QUuid::createUuid().toString());
    for (auto it = openedDatabases_.begin(); it != openedDatabases_.end();)
        if (it->startsWith(id + QChar(0x1f))) it = openedDatabases_.erase(it); else ++it;
    refreshGroupConnectionCounts();
}
int NavigationPane::refreshConnectionStates(
    const QString &disconnectingProfile) {
    int opened = 0;
    for (const auto &p : profiles_) {
        const bool connected = connectionOpen(p.id);
        if (connected)
            ++opened;
        if (auto *item = connectionItem(p.id)) {
            if (!connected && item->data(0, ConnectedRole).toBool() &&
                item->data(0, LoadedRole).toBool() &&
                disconnectingProfile != p.id)
                clearConnectionCatalog(item);
            item->setData(0, ConnectedRole, connected);
            item->setData(0, MutedIconRole, !connected);
            auto font = item->font(0);
            font.setBold(connected);
            item->setFont(0, font);
            const QString endpointText = p.driver == quesail::DatabaseKind::SQLite
                ? p.database
                : p.driver == quesail::DatabaseKind::SerialPort
                    ? QStringLiteral("%1 (%2 %3%4%5)").arg(p.host).arg(p.comm.baudRate).arg(p.comm.dataBits).arg(p.comm.parity).arg(p.comm.stopBits)
                : p.driver == quesail::DatabaseKind::Kubernetes
                    ? (!p.host.isEmpty() ? p.host : (!p.kubernetes.context.isEmpty() ? p.kubernetes.context : p.kubernetes.kubeconfigPath))
                : p.driver == quesail::DatabaseKind::Ldap
                    ? QStringLiteral("%1://%2:%3%4")
                          .arg(p.tls ? QStringLiteral("ldaps") : QStringLiteral("ldap"), p.host)
                          .arg(p.port)
                          .arg(p.ldap.baseDn.isEmpty() ? QString{} : QStringLiteral(" · ") + p.ldap.baseDn)
                : quesail::isObjectStorage(p.driver)
                    ? QStringLiteral("%1%2").arg(p.host, p.objectStorage.bucket.isEmpty() ? QString{} : QStringLiteral("/") + p.objectStorage.bucket)
                : p.host + ":" + QString::number(p.port);
            item->setToolTip(
                0, p.name + " · " + quesail::databaseKindName(p.driver) +
                       " · " + (connected ? "已打开" : "已关闭") +
                       (endpointText.isEmpty() ? QString{} : "\n" + endpointText) +
                       (!p.serverVersion.isEmpty() ? "\n" + p.serverVersion
                                                   : QString{}));
        }
    }
    refreshGroupConnectionCounts();
    return opened;
}
void NavigationPane::openConnection(QTreeWidgetItem *item) {
    if (!item ||
        item->data(0, CatalogRole).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    const auto id = item->data(0, ProfileRole).toString();
    const auto p = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &entry) {
        return entry.id == id;
    });
    const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (p != profiles_.cend()) {
        if (quesail::isCommProtocol(p->driver)) {
            emit infraNodeRequested(id, node);
            return;
        }
        if (p->driver == quesail::DatabaseKind::Ssh) {
            item->setExpanded(true);
            requestLoad(item);
            emit sshRequested(id);
            return;
        }
        if (quesail::isObjectStorage(p->driver) || quesail::isInfraService(p->driver)) {
            item->setExpanded(true);
            requestLoad(item);
            emit infraNodeRequested(id, node);
            return;
        }
        const auto missing = quesail::checkMissingDriverForConnection(*p);
        if (missing.reason == quesail::MissingDriverReason::JdbcJar ||
            missing.reason == quesail::MissingDriverReason::JavaRuntime ||
            missing.reason == quesail::MissingDriverReason::RedisLibrary ||
            missing.reason == quesail::MissingDriverReason::WorkerComponent) {
            emit missingDriverDetected(id, p->driver, missing.managedDownloadAvailable, missing.message);
            return;
        }
    }
    if (!node.expandable) {
        emit sshRequested(id);
        return;
    }
    item->setExpanded(true);
    requestLoad(item);
}

bool NavigationPane::connectionOpen(const QString &id) const {
    return openedSsh_.contains(id) || service_.isConnected(id);
}
QStringList NavigationPane::openConnectionIdsInGroup(const QString &groupId) const { return quesail::ui::collectOpenConnectionIdsInGroup(tree_, groupId, [this](const QString &id) { return connectionOpen(id); }); }
QStringList NavigationPane::openConnectionIds() const { return quesail::ui::collectAllOpenConnectionIds(tree_, [this](const QString &id) { return connectionOpen(id); }); }
QString NavigationPane::connectionGroupName(const QString &groupId) const { for (const auto &g : groups_) if (g.id == groupId) return g.name; return {}; }
int NavigationPane::refreshGroupConnectionCounts() {
    const int total = quesail::ui::refreshAllGroupConnectionCounts(tree_, [this](const QString &id) { return connectionOpen(id); });
    if (closeAllConnectionsBtn_) {
        closeAllConnectionsBtn_->setEnabled(total > 0);
        closeAllConnectionsBtn_->setToolTip(total > 0 ? quesail::trText(QStringLiteral("关闭全部 %1 个已打开连接")).arg(total) : quesail::trText(QStringLiteral("关闭全部连接")));
    }
    return total;
}

void NavigationPane::setSshConnected(const QString &id, bool connected) {
    if (connected) openedSsh_.insert(id); else openedSsh_.remove(id);
    refreshGroupConnectionCounts();
}

QTreeWidgetItem *
NavigationPane::addCatalogItem(QTreeWidgetItem *parent, const QString &id,
                               const quesail::CatalogNode &node, int insertRow) {
    auto *item = node.kind == "connection"
                     ? (parent ? new NavigationOrderItem(parent, {node.name})
                               : new NavigationOrderItem(tree_, {node.name}))
                     : (parent ? new QTreeWidgetItem({node.name})
                               : new QTreeWidgetItem(tree_, {node.name}));
    if (parent && node.kind != "connection")
        parent->insertChild((insertRow >= 0 && insertRow <= parent->childCount()) ? insertRow : catalogInsertionRow(parent, node), item);
    if (node.kind != "connection")
        item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
    item->setData(0, ProfileRole, id);
    item->setData(0, CatalogRole, QVariant::fromValue(node));
    item->setData(0, RequestRole, QUuid::createUuid().toString());
    if ((node.kind == "function" || node.kind == "procedure") &&
        !node.key.isEmpty())
        item->setText(0, quesail::catalogNodeLabel(node));
    if ((node.kind == "column" || node.kind == "parameter") && !node.detail.isEmpty())
        setNavigationAnnotations(item, {}, node.detail.trimmed());
    item->setToolTip(0, catalogItemTooltip(node));
    if (node.expandable)
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    if (node.kind == "database" || node.kind == "schema")
        item->setData(0, MutedIconRole, true);
    if (node.kind == "column")
        return item;
    item->setIcon(0, navigationObjectIcon(node.kind, node.expandable));
    if (node.kind == "redisDatabase") {
        item->setData(0, LoadedRole, true);
        quesail::CatalogNode query;
        query.kind = "redisQuery";
        query.name = "查询";
        query.database = node.database;
        query.expandable = false;
        addCatalogItem(item, id, query);
    }
    if (node.kind == "querySnippets" || node.kind == "queryLibrary" || node.kind == "snippetGroup") {
        item->setData(0,LoadedRole,true);
        renderSnippetChildren(item,node.kind == "snippetGroup" ? node.key : QString{});
    }
    return item;
}
void NavigationPane::expandCatalog(QTreeWidgetItem *item, bool refresh,
                                   bool isolated) {
    if (!item || dialogOpen_)
        return;
    if (isConnectionGroup(item)) {
        if (refresh) {
            bool queued = false;
            for (int i = 0; i < item->childCount(); ++i) {
                const auto *connection = item->child(i);
                if (!connection->data(0, LoadedRole).toBool())
                    continue;
                queueCatalogRefresh(connection->data(0, ProfileRole).toString(), true);
                queued = true;
            }
            emit statusChanged(queued ? "已安排刷新分组中的对象" : "此分组没有已加载的对象");
        }
        return;
    }
    auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (node.kind == "querySnippets" || node.kind == "snippetGroup") {
        if (refresh)
            emit queryLibraryRefreshRequested();
        return;
    }
    if (node.kind == "queryLibrary" || node.kind == "querySnippet")
        return;
    if (node.kind == "tableGroup" || node.kind == "favoriteTables") {
        if (refresh)
            expandCatalog(item->parent(), true, isolated);
        return;
    }
    if (!node.expandable || (!refresh && item->data(0, LoadedRole).toBool()))
        return;
    if (service_.operationBusy() || service_.catalogBusy()) {
        if (catalogRequest_ != item->data(0, RequestRole).toString())
            emit statusChanged("正在处理其他请求，请稍后重试");
        return;
    }
    const auto id = item->data(0, ProfileRole).toString();
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](auto &p) { return p.id == id; });
    if (it == profiles_.end())
        return;
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    setDialogOpen(true);
    const auto dialogClosed = qScopeGuard([this] { setDialogOpen(false); });
    if (it->driver != quesail::DatabaseKind::Ssh && (!prompt_(*it) || !index.isValid())) {
        if (pendingFolder_ && pendingFolder_->parent == index)
            pendingFolder_.reset();
        if (cachedLocation_ && cachedLocation_->waiting == index) {
            cachedLocation_.reset();
            emit statusChanged("对象定位已取消");
        }
        return;
    }
    node.tableProperties[QStringLiteral("catalogObjectLimit")] = effectiveCatalogLimit(id, node);
    attachNavigationCatalogFilter(*this, id, node);
    if (service_.catalog(*it, node, item->data(0, RequestRole).toString(),
                         isolated)) {
        catalogRequest_ = item->data(0, RequestRole).toString();
        emit catalogActivityChanged();
        emit statusChanged("正在读取数据库对象…");
    } else if (cachedLocation_ && cachedLocation_->waiting == index) {
        if (!pendingLoads_.contains(index))
            pendingLoads_ << index;
    } else if (!refresh && item->isExpanded()) {
        requestLoad(item);
    }
}
QString NavigationPane::tableSettingsKey(const QString &id,
                                         const quesail::CatalogNode &n) {
    return id + QChar(0x1f) + n.database + QChar(0x1f) + n.schema;
}
QString NavigationPane::databaseKey(QTreeWidgetItem *item) const {
    return tableSettingsKey(
        item->data(0, ProfileRole).toString(),
        item->data(0, CatalogRole).value<quesail::CatalogNode>());
}
void NavigationPane::openDatabase(QTreeWidgetItem *item, bool openQuery) {
    if (!item) return;
    auto n = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (n.kind != "database" && n.kind != "schema") return;
    const auto key = databaseKey(item);
    if (openQuery) { if (openedDatabases_.contains(key)) emit databaseOpened(item->data(0, ProfileRole).toString(), n); else pendingOpenQueryKey_ = key; }
    item->setExpanded(true); requestLoad(item);
}
void NavigationPane::clearNamespace(QTreeWidgetItem *item) {
    const auto n = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    const auto key = databaseKey(item);
    for (auto it = openedDatabases_.begin(); it != openedDatabases_.end();)
        if (*it == key ||
            (n.kind == "database" &&
             it->startsWith(item->data(0, ProfileRole).toString() +
                            QChar(0x1f) + n.database + QChar(0x1f))))
            it = openedDatabases_.erase(it);
        else
            ++it;
    item->setExpanded(false);
    qDeleteAll(item->takeChildren());
    item->setData(0, LoadedRole, false);
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    item->setData(0, MutedIconRole, true);
    auto font = item->font(0);
    font.setBold(false);
    item->setFont(0, font);
    item->setToolTip(0, "已关闭");
    updateTreePresentation();
}

namespace {
bool same(const quesail::CatalogNode &a, const quesail::CatalogNode &b) {
    return a.kind == b.kind && a.database == b.database &&
           a.schema == b.schema && a.object == b.object && a.key == b.key;
}
auto childIdentity(const quesail::CatalogNode &node) {
    return std::make_tuple(node.kind, node.database, node.schema, node.object,
                           node.key, node.name);
}
} // namespace
void NavigationPane::reconcileCatalogChildren(QTreeWidgetItem *parent, const QVector<quesail::CatalogNode> &nodes, bool truncated) {
    auto children = nodes;
    const auto parentNode = parent->data(0,CatalogRole).value<quesail::CatalogNode>();
    const auto parentProfile = parent->data(0,ProfileRole).toString();
    const auto profile = std::find_if(profiles_.cbegin(),profiles_.cend(),[&](const auto &p){return p.id == parentProfile;});
    if ((parentNode.kind == "database" || parentNode.kind == "schema") && profile != profiles_.cend()) {
        const bool canUseSnippets = parentNode.kind == "database" && quesail::isMySqlFamily(profile->driver);
        quesail::CatalogNode root; root.kind = canUseSnippets ? "querySnippets" : "queryLibrary";
        root.name = "查询库"; root.database = parentNode.database; root.schema = parentNode.schema; root.expandable = canUseSnippets;
        children.append(root);
    }
    std::stable_sort(children.begin(), children.end(), [&](const quesail::CatalogNode &a, const quesail::CatalogNode &b) {
        return catalogChildPriority(parentNode.kind, a.kind) < catalogChildPriority(parentNode.kind, b.kind);
    });
    const bool suppressPaint = children.size() >= 32 && tree_ && tree_->updatesEnabled();
    if (suppressPaint) tree_->setUpdatesEnabled(false);
    const auto restorePaint = qScopeGuard([this, suppressPaint] { if (suppressPaint && tree_) tree_->setUpdatesEnabled(true); });
    using Identity = decltype(childIdentity(quesail::CatalogNode{}));
    std::multimap<Identity, QTreeWidgetItem *> current;
    for (int i = parent->childCount() - 1; i >= 0; --i) {
        auto *child = parent->child(i);
        const auto data = child->data(0, CatalogRole);
        if (data.isValid())
            current.emplace(childIdentity(data.value<quesail::CatalogNode>()),
                            child);
        else
            delete child;
    }
    const auto id = parent->data(0, ProfileRole).toString();
    QTreeWidgetItem *previousItem = nullptr;
    for (const auto &node : children) {
        const auto entry = current.find(childIdentity(node));
        if (entry == current.end()) {
            previousItem = addCatalogItem(parent, id, node, previousItem ? parent->indexOfChild(previousItem) + 1 : 0);
            continue;
        }
        auto *child = entry->second;
        previousItem = child;
        const auto previous = child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (previous.comment != node.comment || previous.detail != node.detail || previous.tableProperties != node.tableProperties || previous.expandable != node.expandable)
            child->setData(0, CatalogRole, QVariant::fromValue(node));
        if (previous.expandable != node.expandable) child->setChildIndicatorPolicy(node.expandable ? QTreeWidgetItem::ShowIndicator : QTreeWidgetItem::DontShowIndicatorWhenChildless);
        if (previous.detail != node.detail || previous.tableProperties != node.tableProperties) {
            child->setToolTip(0, catalogItemTooltip(node));
        }
        if (previous.detail != node.detail && (node.kind == "function" || node.kind == "procedure") && !node.key.isEmpty())
            child->setText(0, quesail::catalogNodeLabel(node));
        current.erase(entry);
    }
    if (truncated)
        return;
    for (const auto &entry : current) {
        auto *child = entry.second;
        std::function<void(QTreeWidgetItem *)> forget =
            [&](QTreeWidgetItem *item) {
                const auto node =
                    item->data(0, CatalogRole).value<quesail::CatalogNode>();
                if (node.kind == "database" || node.kind == "schema")
                    openedDatabases_.remove(databaseKey(item));
                for (int i = 0; i < item->childCount(); ++i)
                    forget(item->child(i));
            };
        forget(child);
        delete child;
    }
}

void NavigationPane::queueRefresh(const QString &profileId) {
    queueCatalogRefresh(profileId, false);
}

void NavigationPane::queueCatalogRefresh(const QString &profileId, bool includeSqliteRoot) {
    const auto profile =
        std::find_if(profiles_.cbegin(), profiles_.cend(),
                     [&](const auto &p) { return p.id == profileId; });
    if (profile == profiles_.cend())
        return;
    const bool schemaList =
        quesail::usesNativePostgres(profile->driver) ||
        profile->driver == quesail::DatabaseKind::SQLServer ||
        quesail::isMongoFamily(profile->driver);
    const QStringList folders{
        "tables",  "views", "materializedViews", "functions", "procedures", "columns",
        "indexes", "foreignKeys", "checks", "constraints", "triggers", "parameters", "packages", "package", "mongoCollection", "tablespaces",
        "searchIndexes", "searchIndex", "searchAliases", "searchAlias", "searchTemplates", "searchTemplate", "placementPolicies", "resourceGroups",
        "vectorDatabases", "vectorDatabase", "vectorCollections", "vectorCollection", "vectorFields", "vectorIndexes", "vectorPartitions",
        "vectorAliases", "vectorTenants", "vectorPropertyIndexes", "consulKeys", "consulPrefix", "consulAcl", "consulTokens", "consulRoles", "consulPolicies", "nacosNamespaces", "nacosNamespace",
        "rabbitVhosts", "rabbitVhost", "rabbitQueues", "rabbitExchanges", "etcdKeys", "etcdDirectory", "kafkaTopics", "kafkaTopic", "kafkaGroups", "pulsarTenants", "pulsarTenant", "pulsarNamespace", "pulsarTopics", "pulsarTopic", "pulsarPartitions", "pulsarSubscriptions", "rocketTopics", "rocketTopic", "rocketGroups", "rocketOffsets", "zooNode", "tdStables", "tdChildren", "cnosStreams", "cnosStream", "hivePartitions", "impalaPartitions", "iotdbDevices", "iotdbDevice", "iotdbMeasurements", "iotdbTableDevices", "neoLabels", "neoTypes", "neoIndexes", "neoConstraints", "nebulaSpace", "nebulaTags", "nebulaEdges"};
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        if (item->data(0, ProfileRole).toString() != profileId ||
            !item->data(0, LoadedRole).toBool())
            continue;
        const auto node =
            item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (!folders.contains(node.kind) &&
            !quesail::isExtendedObjectFolderKind(node.kind) &&
            !quesail::isExtendedObjectKind(node.kind) &&
            !(node.kind == "connection" &&
              (includeSqliteRoot || profile->driver != quesail::DatabaseKind::SQLite)) &&
            !(node.kind == "database" && schemaList))
            continue;
        const QPersistentModelIndex index(tree_->indexFromItem(item));
        if (!refreshItems_.contains(index))
            refreshItems_ << index;
    }
    invalidatePrefetchedCounts(profileId);
    scheduleRefresh();
}

void NavigationPane::requestLoad(QTreeWidgetItem *item) {
    if (!item || !item->data(0, CatalogRole).isValid() ||
        !item->data(0, CatalogRole).value<quesail::CatalogNode>().expandable)
        return;
    if (item->data(0, LoadedRole).toBool()) {
        queueCountPrefetch(item);
        return;
    }
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    if (!pendingLoads_.contains(index))
        pendingLoads_ << index;
    scheduleRefresh();
}

void NavigationPane::scheduleRefresh() {
    if (refreshScheduled_ || menuOpen_ || dialogOpen_ ||
        service_.operationBusy() || service_.catalogBusy() ||
        !refreshRequest_.isEmpty() ||
        (pendingLoads_.isEmpty() && refreshItems_.isEmpty() &&
         (countPrefetch_ || countParents_.isEmpty())))
        return;
    refreshScheduled_ = true;
    QTimer::singleShot(pendingLoads_.isEmpty() ? 50 : 0, this, [this] {
        refreshScheduled_ = false;
        refreshNextItem();
    });
}

void NavigationPane::refreshNextItem() {
    if (service_.operationBusy() || service_.catalogBusy() || menuOpen_ ||
        dialogOpen_ || !refreshRequest_.isEmpty())
        return;
    // Keep explicit expansions queued while the single catalog worker is busy.
    while (!pendingLoads_.isEmpty()) {
        const auto index = pendingLoads_.takeFirst();
        if (!index.isValid())
            continue;
        auto *item = tree_->itemFromIndex(index);
        if (!item->isExpanded())
            continue;
        const bool refreshForLocation = cachedLocation_ && cachedLocation_->waiting == index &&
                                        item->data(0, LoadedRole).toBool();
        expandCatalog(item, refreshForLocation);
        if (service_.operationBusy() || service_.catalogBusy())
            return;
    }
    while (!refreshItems_.isEmpty()) {
        const auto index = refreshItems_.takeFirst();
        if (!index.isValid())
            continue;
        auto *item = tree_->itemFromIndex(index);
        const auto id = item->data(0, ProfileRole).toString();
        const auto profile =
            std::find_if(profiles_.cbegin(), profiles_.cend(),
                         [&](const auto &p) { return p.id == id; });
        if (profile == profiles_.cend())
            continue;
        const auto request = item->data(0, RequestRole).toString();
        auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        auto connection = *profile;
        if (node.kind == "connection") {
            node.database.clear();
            if (quesail::isMySqlFamily(connection.driver))
                connection.database.clear();
            else if (connection.driver == quesail::DatabaseKind::PostgreSQL)
                connection.database = "postgres";
            else if (connection.driver == quesail::DatabaseKind::SQLServer)
                connection.database = "master";
        }
        node.tableProperties[QStringLiteral("catalogObjectLimit")] = effectiveCatalogLimit(id, node);
    attachNavigationCatalogFilter(*this, id, node);
        if (service_.catalog(connection, node, request, true)) {
            refreshRequest_ = request;
            catalogRequest_ = request;
            emit catalogActivityChanged();
            return;
        }
        refreshItems_.prepend(index);
        return;
    }
    prefetchNextCounts();
}

bool NavigationPane::prefetchCountsEnabled() const {
    return objectNavigation_.showCounts && objectNavigation_.prefetchCounts;
}

void NavigationPane::queueCountPrefetch(QTreeWidgetItem *parent) {
    if (!prefetchCountsEnabled() || !expandedCatalogPath(parent) ||
        !parent->data(0, LoadedRole).toBool())
        return;
    const auto index = indexFor(parent);
    if (countParents_.contains(index) ||
        (countPrefetch_ && countPrefetch_->parent == index && !countPrefetch_->stop->load()))
        return;
    for (int i = 0; i < parent->childCount(); ++i) {
        const auto *child = parent->child(i);
        if (!child->isHidden() && !child->isExpanded() && !child->data(0, LoadedRole).toBool() &&
            isCountableCatalogFolder(child->data(0, CatalogRole).value<quesail::CatalogNode>().kind)) {
            countParents_ << index;
            scheduleRefresh();
            return;
        }
    }
}

void NavigationPane::prefetchNextCounts() {
    if (!prefetchCountsEnabled() || countPrefetch_)
        return;
    while (!countParents_.isEmpty()) {
        const auto parentIndex = countParents_.takeFirst();
        auto *parent = itemFor(parentIndex);
        if (!expandedCatalogPath(parent) || !parent->data(0, LoadedRole).toBool())
            continue;
        const auto id = parentIndex.data(ProfileRole).toString();
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &value) { return value.id == id; });
        if (profile == profiles_.cend())
            continue;

        QVector<QPersistentModelIndex> targets;
        QVector<quesail::CatalogNode> folders;
        constexpr int maxPrefetchBatch = 16;
        for (int i = 0; i < parent->childCount() && folders.size() < maxPrefetchBatch; ++i) {
            auto *child = parent->child(i);
            auto node = child->data(0, CatalogRole).value<quesail::CatalogNode>();
            if (child->isHidden() || child->isExpanded() || child->data(0, LoadedRole).toBool() ||
                !child->data(0, PrefetchedCountRole).isNull() ||
                !isCountableCatalogFolder(node.kind))
                continue;
            node.tableProperties[QStringLiteral("catalogObjectLimit")] = effectiveCatalogLimit(id, node);
    attachNavigationCatalogFilter(*this, id, node);
            folders << node;
            targets << indexFor(child);
        }
        if (targets.isEmpty())
            continue;
        auto request = QUuid::createUuid().toString();
        auto stop = quesail::cancellation();
        if (service_.catalogCounts(*profile, folders, objectNavigation_.showSystemObjects, request, stop)) {
            countPrefetch_ = CountPrefetch{parentIndex, std::move(targets), std::move(request), std::move(stop)};
            return;
        }
    }
}

void NavigationPane::applyPrefetchedCounts(const QString &request,
                                           const QVector<quesail::CatalogChildCount> &counts) {
    if (!countPrefetch_ || countPrefetch_->request != request)
        return;
    const auto completed = std::move(*countPrefetch_);
    countPrefetch_.reset();
    const auto next = qScopeGuard([this] { scheduleRefresh(); });
    auto *parent = itemFor(completed.parent);
    if (!prefetchCountsEnabled() || !expandedCatalogPath(parent))
        return;
    if (completed.stop->load()) {
        queueCountPrefetch(parent);
        return;
    }

    bool changed = false;
    for (int i = 0; i < counts.size() && i < completed.folders.size(); ++i) {
        auto *folder = itemFor(completed.folders.at(i));
        const auto &count = counts.at(i);
        if (count.count < 0 || !folder || folder->parent() != parent ||
            folder->data(0, LoadedRole).toBool())
            continue;
        folder->setData(0, PrefetchedCountRole, catalogCountText(count.count, count.truncated));
        changed = true;
    }
    if (changed)
        updateTreePresentation();
}

void NavigationPane::invalidatePrefetchedCounts(const QString &profileId) {
    if (countPrefetch_ && (profileId.isEmpty() ||
        countPrefetch_->parent.data(ProfileRole).toString() == profileId))
        countPrefetch_->stop->store(true);
    bool changed = false;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        if ((!profileId.isEmpty() && item->data(0, ProfileRole).toString() != profileId) ||
            !item->data(0, PrefetchedCountRole).isValid())
            continue;
        item->setData(0, PrefetchedCountRole, QVariant{});
        queueCountPrefetch(item->parent());
        changed = true;
    }
    if (changed)
        updateTreePresentation();
}
QTreeWidgetItem *
NavigationPane::catalogItem(const QString &id,
                            const quesail::CatalogNode &node) const {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it)
        if ((*it)->data(0, ProfileRole).toString() == id &&
            same((*it)->data(0, CatalogRole).value<quesail::CatalogNode>(),
                 node))
            return *it;
    return nullptr;
}
void NavigationPane::renderTableFolder(
    QTreeWidgetItem *folder, const QVector<quesail::CatalogNode> &nodes,
    bool truncated) {
    const auto node =
        folder->data(0, CatalogRole).value<quesail::CatalogNode>();
    const auto settings = tableSettings_.value(databaseKey(folder)).toObject();
    const auto members = settings["members"].toObject();
    QSet<QString> favoriteNames;
    for (const auto &fav : settings["favorites"].toArray())
        favoriteNames.insert(fav.toString());
    QVector<quesail::CatalogNode> top;
    QVector<quesail::CatalogNode> favoriteNodes;
    QHash<QString, QVector<quesail::CatalogNode>> groups;
    for (auto value : settings["groups"].toArray()) {
        auto group = node;
        group.kind = "tableGroup";
        group.name = value.toString();
        group.object.clear();
        groups.insert(group.name, {});
        top << group;
    }
    for (const auto &table : nodes) {
        if (favoriteNames.contains(table.object))
            favoriteNodes << table;
        auto group = groups.find(members[table.object].toString());
        if (group == groups.end())
            top << table;
        else
            group.value() << table;
    }
    if (!favoriteNodes.isEmpty()) {
        auto favFolder = node;
        favFolder.kind = "favoriteTables";
        favFolder.name = "收藏";
        favFolder.object.clear();
        top.prepend(favFolder);
    }
    const bool prevUpdates = tree_->updatesEnabled(); if (prevUpdates) tree_->setUpdatesEnabled(false);
    const auto restoreUpdates = qScopeGuard([this, prevUpdates] { if (prevUpdates && tree_) tree_->setUpdatesEnabled(true); });
    reconcileCatalogChildren(folder, top, truncated);
    for (int i = 0; i < folder->childCount(); ++i) {
        auto *item = folder->child(i);
        const auto group =
            item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (group.kind == "favoriteTables") {
            item->setData(0, LoadedRole, true);
            item->setData(0, CatalogTruncatedRole, truncated);
            reconcileCatalogChildren(item, favoriteNodes, truncated);
            continue;
        }
        if (group.kind != "tableGroup" || !groups.contains(group.name))
            continue;
        item->setData(0, LoadedRole, true);
        item->setData(0, CatalogTruncatedRole, truncated);
        reconcileCatalogChildren(item, groups.value(group.name), truncated);
    }
}

bool NavigationPane::isFavoriteTable(const QString &id, const quesail::CatalogNode &node) const {
    if (node.kind != "table" || node.object.isEmpty())
        return false;
    const auto settings = tableSettings_.value(tableSettingsKey(id, node)).toObject();
    for (const auto &fav : settings["favorites"].toArray())
        if (fav.toString() == node.object)
            return true;
    return false;
}

void NavigationPane::toggleFavoriteTable(const QString &id, const quesail::CatalogNode &node) {
    if (service_.busy() || dialogOpen_ || node.kind != "table" || node.object.isEmpty())
        return;
    const auto key = tableSettingsKey(id, node);
    auto settings = tableSettings_.value(key).toObject();
    auto favorites = settings["favorites"].toArray();
    bool removed = false;
    for (qsizetype i = 0; i < favorites.size(); ++i) {
        if (favorites.at(i).toString() == node.object) {
            favorites.removeAt(i);
            removed = true;
            break;
        }
    }
    if (!removed)
        favorites.append(node.object);
    settings["favorites"] = favorites;
    auto updated = tableSettings_;
    updated[key] = settings;
    if (!saveTableSettings_(updated))
        return;
    tableSettings_ = std::move(updated);
    regroupTables(id, node);
    emit statusChanged(removed ? quesail::trText(QString("已取消收藏 %1")).arg(node.object) : quesail::trText(QString("已收藏表 %1")).arg(node.object));
}
void NavigationPane::manageTableGroup(const QString &id,
                                      const quesail::CatalogNode &node,
                                      TableGroupAction action, QString name) {
    if (service_.busy() || dialogOpen_)
        return;
    const bool renaming = action == TableGroupAction::Rename;
    const bool naming = action == TableGroupAction::Create || renaming;
    if (naming) {
        name = askName(renaming ? "重命名表组" : "新建表组", "组名",
                       renaming ? node.name : QString{});
        if (name.isEmpty())
            return;
        if (name.size() > 64) {
            quesail::ui::MessageDialog::information(this, "名称过长", "组名最多 64 个字符。");
            return;
        }
    }

    const auto key = tableSettingsKey(id, node);
    auto settings = tableSettings_.value(key).toObject();
    auto names = settings["groups"].toArray();
    auto members = settings["members"].toObject();
    if (naming && names.contains(name) && !(renaming && name == node.name)) {
        quesail::ui::MessageDialog::information(this, "名称重复", "该表组已存在。");
        return;
    }

    switch (action) {
    case TableGroupAction::Create:
        names.append(name);
        if (node.kind == "table")
            members[node.object] = name;
        break;
    case TableGroupAction::Assign:
        members[node.object] = name;
        break;
    case TableGroupAction::Remove:
        members.remove(node.object);
        break;
    case TableGroupAction::Rename:
    case TableGroupAction::Delete:
        for (qsizetype i = 0; i < names.size(); ++i) {
            if (names.at(i).toString() != node.name)
                continue;
            if (renaming)
                names.replace(i, name);
            else
                names.removeAt(i);
            break;
        }
        for (auto member = members.begin(); member != members.end();) {
            if (member.value().toString() != node.name) {
                ++member;
            } else if (renaming) {
                member.value() = name;
                ++member;
            } else {
                member = members.erase(member);
            }
        }
        break;
    }

    settings["groups"] = names;
    settings["members"] = members;
    auto updated = tableSettings_;
    updated[key] = settings;
    if (!saveTableSettings_(updated))
        return;
    tableSettings_ = std::move(updated);
    regroupTables(id, node);
}

void NavigationPane::updateTableSettingsForObjectChange(
    const QString &id, const quesail::CatalogNode &node,
    const QString &newName) {
    const auto key = tableSettingsKey(id, node);
    auto settings = tableSettings_.value(key).toObject();
    for (const auto &field : {"members", "profiles"}) {
        auto entries = settings[field].toObject();
        const auto previous = entries.take(node.object);
        if (!newName.isEmpty() && !previous.isUndefined())
            entries[newName] = previous;
        settings[field] = entries;
    }
    auto favorites = settings["favorites"].toArray();
    for (qsizetype i = 0; i < favorites.size(); ++i) {
        if (favorites.at(i).toString() == node.object) {
            if (newName.isEmpty())
                favorites.removeAt(i);
            else
                favorites.replace(i, newName);
            break;
        }
    }
    settings["favorites"] = favorites;
    tableSettings_[key] = settings;
    saveTableSettings_(tableSettings_);
}

void NavigationPane::removeTableSettings(const QString& id, const QVector<quesail::CatalogNode>& nodes) {
    auto updated = tableSettings_;
    for (const auto& node : nodes) {
        if (node.kind!="table") continue;
        const auto key=tableSettingsKey(id,node);
        if (!updated.contains(key)) continue;
        auto settings=updated.value(key).toObject();
        for (const auto* field : {"members","profiles"}) {
            auto entries=settings.value(field).toObject();
            if (entries.contains(node.object)) {
                entries.remove(node.object);
                settings[field]=entries;
            }
        }
        auto favorites = settings["favorites"].toArray();
        for (qsizetype i = favorites.size() - 1; i >= 0; --i) {
            if (favorites.at(i).toString() == node.object)
                favorites.removeAt(i);
        }
        settings["favorites"] = favorites;
        updated[key]=settings;
    }
    if (updated!=tableSettings_ && saveTableSettings_(updated)) tableSettings_=std::move(updated);
}

void NavigationPane::regroupTables(const QString &id,
                                   const quesail::CatalogNode &node) {
    for (QTreeWidgetItemIterator i(tree_); *i; ++i) {
        auto n = (*i)->data(0, CatalogRole).value<quesail::CatalogNode>();
        if ((*i)->data(0, ProfileRole).toString() != id || n.kind != "tables" ||
            n.database != node.database || n.schema != node.schema ||
            !(*i)->data(0, LoadedRole).toBool())
            continue;
        auto *folder = *i;
        QVector<quesail::CatalogNode> nodes;
        std::function<void(QTreeWidgetItem *)> collect =
            [&](QTreeWidgetItem *p) {
                for (int j = 0; j < p->childCount(); ++j) {
                    auto *child = p->child(j);
                    auto n = child->data(0, CatalogRole)
                                 .value<quesail::CatalogNode>();
                    if (n.kind == "table")
                        nodes << n;
                    else if (n.kind == "tableGroup")
                        collect(child);
                }
            };
        collect(folder);
        qDeleteAll(folder->takeChildren());
        renderTableFolder(folder, nodes, folder->data(0, CatalogTruncatedRole).toBool());
        updateTreePresentation();
        tree_->setCurrentItem(folder);
        return;
    }
}
void NavigationPane::applyCatalogResult(const QString &request,
                                        const quesail::CatalogResult &result) {
    // Menu handlers can keep item pointers across the nested menu event loop.
    // Apply completed navigation reads after those handlers have returned.
    if (menuOpen_) {
        deferredResults_.push_back({request, result});
        return;
    }
    const quesail::OperationTimer timing(quesail::TimedOperation::ApplyCatalog);
    const bool background = request == refreshRequest_;
    if (background)
        refreshRequest_.clear();
    emit catalogActivityChanged();
    if (catalogRequest_ == request)
        catalogRequest_.clear();
    const auto next = qScopeGuard([this] { scheduleRefresh(); });
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        if (item->data(0, RequestRole).toString() != request)
            continue;
        const bool locating = cachedLocation_ && cachedLocation_->waiting == tree_->indexFromItem(item);
        const bool restoring = navigationRestore_ && navigationRestore_->waiting == tree_->indexFromItem(item);
        item->setData(0, PrefetchedCountRole, QVariant{});
        QString requestedFolder;
        if (pendingFolder_ &&
            pendingFolder_->parent == tree_->indexFromItem(item)) {
            requestedFolder = std::move(pendingFolder_->kind);
            pendingFolder_.reset();
        }
        emit serverInfoReceived(item->data(0, ProfileRole).toString(),
                                result.serverVersion, result.detectedVersion);
        if (!result.error.isEmpty() || result.cancelled) {
            if (restoring) {
                handleNavigationRestoreFailure(item);
                return;
            }
            if (!result.cancelled) {
                const QString pid = item->data(0, ProfileRole).toString();
                auto dropPid = [&](QList<QPersistentModelIndex> &q) { q.erase(std::remove_if(q.begin(), q.end(), [&](const auto &idx) { return !idx.isValid() || idx.data(ProfileRole).toString() == pid; }), q.end()); };
                dropPid(refreshItems_); dropPid(pendingLoads_); dropPid(countParents_);
                if (countPrefetch_ && (!countPrefetch_->parent.isValid() || countPrefetch_->parent.data(ProfileRole).toString() == pid)) { if (countPrefetch_->stop) countPrefetch_->stop->store(true); countPrefetch_.reset(); }
            }
            if (background) { item->setToolTip(0, result.cancelled ? "自动刷新已停止" : result.error); break; }
            reconcileCatalogChildren(item, {}, false);
            item->setData(0, LoadedRole, false);
            item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            const QString noteText = result.cancelled ? QStringLiteral("已停止，右键刷新重试")
                                                      : QStringLiteral("加载失败，右键刷新重试");
            auto *note = new QTreeWidgetItem({noteText});
            quesail::CatalogNode noteNode;
            noteNode.kind = QStringLiteral("note");
            noteNode.name = noteText;
            note->setData(0, CatalogRole, QVariant::fromValue(noteNode));
            item->insertChild(catalogInsertionRow(item), note);
            note->setToolTip(0, quesail::ui::translateErrorText(result.error));
            if (locating)
                cachedLocation_.reset();
            emit statusChanged(quesail::trText(result.cancelled ? QStringLiteral("对象加载已停止")
                                                              : QStringLiteral("对象加载失败")));
            updateTreePresentation();
            if (!result.cancelled) {
                const QString pid = item->data(0, ProfileRole).toString();
                const auto prof = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == pid; });
                if (prof != profiles_.cend() && quesail::detectExpiredPasswordSupport(*prof, result.error).supported) emit passwordExpiredDetected(pid, result.error);
                else emit errorOccurred(quesail::trText(QStringLiteral("对象加载失败")), quesail::ui::translateErrorText(result.error));
            }
            return;
        }
        item->setData(0, LoadedRole, true);
        item->setData(0, CatalogTruncatedRole, result.truncated);
        auto loadedNode = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        const bool isNamespace = loadedNode.kind == "database" || loadedNode.kind == "schema";
        const auto nsKey = isNamespace ? databaseKey(item) : QString{};
        const bool newlyOpened = isNamespace && !openedDatabases_.contains(nsKey);
        if (isNamespace) {
            openedDatabases_.insert(databaseKey(item));
            auto font = item->font(0);
            font.setBold(true);
            item->setFont(0, font);
            item->setToolTip(0, "已打开");
            item->setData(0, MutedIconRole, false);
        } else if (loadedNode.kind != "connection") {
            item->setToolTip(0, loadedNode.detail);
        }
        const auto profileId = item->data(0, ProfileRole).toString();
        if (loadedNode.kind == "tables")
            renderTableFolder(item, result.nodes, result.truncated);
        else
            reconcileCatalogChildren(item, result.nodes, result.truncated);
        item->setData(0, CatalogFilteredOutRole, result.filteredOutCount);
        appendNavigationFilteredEmptyNote(*this, item, result);
        if (result.truncated) {
            auto *more =
                new QTreeWidgetItem({quesail::trText(QStringLiteral("已达到对象读取上限，列表可能不完整"))});
            item->insertChild(catalogInsertionRow(item), more);
            more->setFlags(Qt::ItemIsEnabled);
        }
        item->setChildIndicatorPolicy(
            QTreeWidgetItem::DontShowIndicatorWhenChildless);
        if (!background && !restoring)
            emit statusChanged(
                quesail::trText(QString("已加载 %1 个对象")).arg(result.nodes.size()));
        updateTreePresentation();
        queueCountPrefetch(item);
        emit catalogLoaded(profileId, loadedNode, result);
        const bool openQuery = newlyOpened && !background && !locating && !restoring && pendingOpenQueryKey_ == nsKey;
        if (isNamespace && pendingOpenQueryKey_ == nsKey) pendingOpenQueryKey_.clear();
        if (openQuery) emit databaseOpened(profileId, loadedNode);
        if (restoring) onNavigationRestoreCatalogLoaded(item);
        if (locating && cachedLocation_) advanceCachedLocation();
        if (!requestedFolder.isEmpty() && item->isExpanded() && !item->isHidden()) advanceFolderNavigation(item, requestedFolder);
        break;
    }
}
QTreeWidgetItem *NavigationPane::firstConnectionInSubtree(QTreeWidgetItem *item) const {
    if (!item)
        return nullptr;
    if (!isConnectionGroup(item) &&
        item->data(0, CatalogRole).value<quesail::CatalogNode>().kind == QLatin1String("connection")) {
        return item;
    }
    for (int i = 0; i < item->childCount(); ++i) {
        if (auto *found = firstConnectionInSubtree(item->child(i)))
            return found;
    }
    return nullptr;
}

QTreeWidgetItem *NavigationPane::firstPreferredNamespaceChild(QTreeWidgetItem *parent) const {
    if (!parent)
        return nullptr;
    const auto id = parent->data(0, ProfileRole).toString();
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
    const auto driver = profile != profiles_.cend() ? profile->driver : quesail::DatabaseKind::Unknown;

    QTreeWidgetItem *visibleNonSystem = nullptr;
    QTreeWidgetItem *anyNonSystem = nullptr;
    QTreeWidgetItem *visibleAny = nullptr;
    QTreeWidgetItem *firstAny = nullptr;
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        const auto node = child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (node.kind != QLatin1String("database") && node.kind != QLatin1String("schema"))
            continue;
        if (!firstAny)
            firstAny = child;
        if (!child->isHidden() && !visibleAny)
            visibleAny = child;
        if (!quesail::isSystemCatalogNode(driver, node)) {
            if (!anyNonSystem)
                anyNonSystem = child;
            if (!child->isHidden() && !visibleNonSystem) {
                visibleNonSystem = child;
                break;
            }
        }
    }
    if (visibleNonSystem)
        return visibleNonSystem;
    if (anyNonSystem)
        return anyNonSystem;
    return visibleAny ? visibleAny : firstAny;
}

void NavigationPane::advanceFolderNavigation(QTreeWidgetItem *item, const QString &kind) {
    if (!item)
        return;
    if (openNavigationFolder(item, kind))
        return;
    if (!item->data(0, LoadedRole).toBool()) {
        const auto n = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (n.kind == QLatin1String("connection")) {
            const auto id = item->data(0, ProfileRole).toString();
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                              [&](const auto &p) { return p.id == id; });
            if (profile == profiles_.cend() ||
                quesail::isNonDatabaseConnection(profile->driver) ||
                quesail::isCommandDatabase(profile->driver) ||
                !n.expandable) {
                emit statusChanged("当前连接不支持此对象目录");
                return;
            }
            pendingFolder_ = FolderNavigation{tree_->indexFromItem(item), kind};
            openConnection(item);
            if (!item->isExpanded()) {
                pendingFolder_.reset();
                return;
            }
            emit statusChanged("正在等待对象目录加载…");
            return;
        }
        pendingFolder_ = FolderNavigation{tree_->indexFromItem(item), kind};
        item->setExpanded(true);
        requestLoad(item);
        emit statusChanged("正在等待对象目录加载…");
        return;
    }
    if (auto *nextNamespace = firstPreferredNamespaceChild(item)) {
        item->setExpanded(true);
        advanceFolderNavigation(nextNamespace, kind);
        return;
    }
    item->setExpanded(true);
    emit statusChanged("当前目录下没有对应的对象分类，请检查所选数据库或 Schema");
}

void NavigationPane::navigateFolder(const QString &kind) {
    cachedLocation_.reset();
    pendingFolder_.reset();
    auto *item = tree_->currentItem();
    if (item && isConnectionGroup(item))
        item = firstConnectionInSubtree(item);
    while (item) {
        if (isConnectionGroup(item)) {
            item = nullptr;
            break;
        }
        auto n = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (n.kind == kind) {
            tree_->scrollToItem(item);
            item->setExpanded(true);
            emit objectsRequested(item);
            return;
        }
        if (n.kind == "schema" || n.kind == "database" || n.kind == "connection")
            break;
        item = item->parent();
    }
    if (!item) {
        emit statusChanged("请先选择数据库连接");
        return;
    }
    advanceFolderNavigation(item, kind);
}

bool NavigationPane::openNavigationFolder(QTreeWidgetItem *parent,
                                          const QString &kind) {
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        if (child->data(0, CatalogRole).value<quesail::CatalogNode>().kind !=
            kind)
            continue;
        tree_->setCurrentItem(child);
        tree_->scrollToItem(child);
        emit objectsRequested(child);
        return true;
    }
    return false;
}

void NavigationPane::setCatalogObjectLimit(int limit) {
    const int clamped = std::clamp(limit, kMinCatalogObjectLimit, kMaxCatalogObjectLimit);
    if (catalogObjectLimit_ == clamped)
        return;
    catalogObjectLimit_ = clamped;
    updateTreePresentation();
}

int NavigationPane::effectiveCatalogLimit(const QString &profileId,
                                          const quesail::CatalogNode &node) const {
    const auto it = folderCatalogLimits_.constFind(folderLimitKey(profileId, node));
    if (it != folderCatalogLimits_.cend())
        return std::clamp(it.value(), kMinCatalogObjectLimit, kMaxCatalogObjectLimit);
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == profileId; });
    if (profile != profiles_.cend() &&
        profile->advanced.catalogObjectLimit >= kMinCatalogObjectLimit &&
        profile->advanced.catalogObjectLimit <= kMaxCatalogObjectLimit) {
        return profile->advanced.catalogObjectLimit;
    }
    return catalogObjectLimit_;
}

void NavigationPane::setObjectNavigationSettings(const ObjectNavigationSettings &settings) {
    const auto visibilityChanged = settings.showSystemObjects != objectNavigation_.showSystemObjects ||
                                   settings.showColumns != objectNavigation_.showColumns;
    const bool limitChanged = settings.catalogObjectLimit != objectNavigation_.catalogObjectLimit;
    const bool recount = visibilityChanged || settings.showCounts != objectNavigation_.showCounts ||
                         settings.prefetchCounts != objectNavigation_.prefetchCounts ||
                         settings.showTableRowCounts != objectNavigation_.showTableRowCounts;
    objectNavigation_ = settings;
    if (limitChanged)
        catalogObjectLimit_ = std::clamp(settings.catalogObjectLimit, kMinCatalogObjectLimit, kMaxCatalogObjectLimit);
    if (recount) {
        countParents_.clear();
        invalidatePrefetchedCounts();
    }
    updateTreePresentation();
    if (recount && prefetchCountsEnabled())
        for (QTreeWidgetItemIterator it(tree_); *it; ++it)
            queueCountPrefetch(*it);
    if (!visibilityChanged)
        return;
    auto *current = tree_->currentItem();
    auto *visible = current;
    for (auto *ancestor = current; ancestor; ancestor = ancestor->parent())
        if (ancestor->isHidden())
            visible = ancestor->parent();
    if (visible != current)
        tree_->setCurrentItem(visible);
    scheduleCachedSearch();
}

void NavigationPane::updateTreePresentation() {
    const QSignalBlocker block(tree_);
    const QStringList hiddenPrefixes =
        quesail::parseHiddenTablePrefixes(objectNavigation_.hiddenTablePrefixes);
    QHash<QString, quesail::DatabaseKind> drivers;
    if (!objectNavigation_.showSystemObjects)
        for (const auto &profile : profiles_)
            drivers.insert(profile.id, profile.driver);

    const auto allowed = [&](QTreeWidgetItem *item, const quesail::CatalogNode &node) {
        if (!objectNavigation_.showColumns && (node.kind == "columns" || node.kind == "column"))
            return false;
        const auto driver = drivers.constFind(item->data(0, ProfileRole).toString());
        return driver == drivers.cend() || node.kind == "connection" ||
               !quesail::isSystemCatalogNode(driver.value(), node);
    };
    std::function<void(QTreeWidgetItem *)> update =
        [&](QTreeWidgetItem *item) {
            const auto data = item->data(0, CatalogRole);
            const auto node = data.value<quesail::CatalogNode>();
            const bool visible = !data.isValid() || allowed(item, node);
            item->setHidden(!visible);
            if (!visible)
                return;
            if (node.kind == "table" || node.kind == "view" || node.kind == "materializedView") {
                const QString display = quesail::formatTableDisplayName(node.name, hiddenPrefixes);
                if (item->text(0) != display)
                    item->setText(0, display);
                if (display != node.name && item->toolTip(0).isEmpty())
                    item->setToolTip(0, node.name);
            }
            if (data.isValid()) {
                const bool truncated = item->data(0, CatalogTruncatedRole).toBool();
                auto *limitTarget = item;
                if ((node.kind == "tableGroup" || node.kind == "favoriteTables") && item->parent())
                    limitTarget = item->parent();
                const int limit = effectiveCatalogLimit(
                    limitTarget->data(0, ProfileRole).toString(),
                    limitTarget->data(0, CatalogRole).value<quesail::CatalogNode>());
                const QString updatedTip = withTruncationTooltip(item->toolTip(0), truncated, limit);
                if (item->toolTip(0) != updatedTip)
                    item->setToolTip(0, updatedTip);
            }
            const bool connectionGroup = item->data(0, GroupRole).isValid();
            if (connectionGroup) { for (int i = 0; i < item->childCount(); ++i) update(item->child(i)); return; }
            const bool countChildren = objectNavigation_.showCounts && node.kind != "redisDatabase" && node.kind != "connection" && item->data(0, LoadedRole).toBool();
            bool showChildCount = countChildren && isCatalogObjectCollection(node.kind);
            int count = 0;
            for (int i = 0; i < item->childCount(); ++i) {
                auto *child = item->child(i);
                update(child);
                if (!countChildren)
                    continue;
                const auto childData = child->data(0, CatalogRole);
                if (!childData.isValid())
                    continue;
                const auto entry = childData.value<quesail::CatalogNode>();
                if (entry.kind == "favoriteTables") {
                    continue;
                } else if (node.kind == "tables" && entry.kind == "tableGroup") {
                    if (!allowed(child, entry))
                        continue;
                    for (int j = 0; j < child->childCount(); ++j) {
                        auto *table = child->child(j);
                        const auto tableNode = table->data(0, CatalogRole).value<quesail::CatalogNode>();
                        if (tableNode.kind == "table" && allowed(table, tableNode))
                            ++count;
                    }
                } else if (connectionGroup ? entry.kind == "connection" : isNavigationObject(entry.kind)) {
                    showChildCount = true;
                    if (allowed(child, entry))
                        ++count;
                }
            }
            QString countText;
            if (objectNavigation_.showCounts && node.kind == "redisDatabase") {
                const auto keys = node.tableProperties.value("REDIS_KEY_COUNT").toLongLong();
                if (keys > 0)
                    countText = QString::number(keys);
            }
            if (showChildCount)
                countText = catalogCountText(count, item->data(0, CatalogTruncatedRole).toBool());
            else if (objectNavigation_.showCounts && objectNavigation_.showTableRowCounts && node.kind == "table") {
                if (const auto rows = quesail::extractTableRowCount(node.tableProperties))
                    countText = quesail::formatCompactRowCount(*rows);
            } else if (prefetchCountsEnabled() && !item->data(0, LoadedRole).toBool())
                countText = item->data(0, PrefetchedCountRole).toString();
            QString comment;
            if (objectNavigation_.showComments && data.isValid()) {
                comment = node.comment.simplified();
                if (comment.isEmpty())
                    comment = node.tableProperties.value("TABLE_COMMENT").toString().simplified();
                if (comment.size() > 240)
                    comment = comment.left(240) + "…";
            }
            const QString inlineTag = ((node.kind == "function" || node.kind == "procedure") && node.key.isEmpty())
                ? (!node.detail.trimmed().isEmpty() ? node.detail.trimmed() : (node.kind == "function" ? QStringLiteral("FUNCTION") : QStringLiteral("PROCEDURE")))
                : (node.kind == "column" || node.kind == "parameter") ? node.detail.trimmed()
                : ((node.kind == "partition" || node.kind == "subpartition") ? node.tableProperties.value(QStringLiteral("partitionSummary")).toString().trimmed() : QString{});
            if (!inlineTag.isEmpty()) comment = comment.isEmpty() ? inlineTag : inlineTag + QStringLiteral(" · ") + comment;
            applyNavigationFilterAnnotations(*this, item, countText, comment);
            setNavigationAnnotations(item, countText, comment);
        };
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
        update(tree_->topLevelItem(i));
    refreshGroupConnectionCounts();
}

namespace {
QVector<quesail::CatalogNode> cachedObjectPath(const quesail::ConnectionProfile &profile,
                                             const quesail::CachedObjectName &match,
                                             const QJsonObject &tableSettings) {
    if (match.kind == QLatin1String("connection"))
        return {};
    using quesail::DatabaseKind;
    const auto driver = profile.driver;
    const bool sparkCatalog = quesail::usesSparkObjectDialect(driver) &&
        (driver==DatabaseKind::SparkSql || !match.database.isEmpty());
    const bool schemaAtRoot = driver!=DatabaseKind::Kylin && !sparkCatalog && (quesail::usesSchemaAtConnection(driver) ||
                              quesail::isManualJdbc(driver) || driver == DatabaseKind::DuckDb ||
                              driver == DatabaseKind::IvorySql) && !quesail::hasGaussDatabaseNode(driver) &&
                              driver!=DatabaseKind::Snowflake && driver!=DatabaseKind::DatabricksSql;
    const bool hasDatabase = !schemaAtRoot && driver != DatabaseKind::Access;
    const bool hasSchema = schemaAtRoot || driver==DatabaseKind::KwDb || driver==DatabaseKind::Kylin || sparkCatalog || quesail::usesNativePostgres(driver) ||
                           quesail::isTrinoFamily(driver) || driver == DatabaseKind::SQLServer ||
                           quesail::hasGaussDatabaseNode(driver) || usesPostgresDatabaseCatalogJdbc(driver) ||
                           driver==DatabaseKind::Snowflake || driver==DatabaseKind::DatabricksSql;
    quesail::CatalogNode scope;
    if (sparkCatalog && driver==DatabaseKind::Kyuubi) scope.tableProperties["kyuubiSparkCatalog"]=true;
    if (driver == DatabaseKind::SQLite) {
        scope.database = scope.schema = "main";
    } else if (driver == DatabaseKind::DuckDb) {
        scope.database = profile.database;
    } else if (hasDatabase) {
        scope.database = (match.kind == "database" || match.kind == "redisDatabase") ? match.name : match.database;
        if (scope.database.isEmpty())
            scope.database = profile.database;
    }
    if (hasSchema)
        scope.schema = match.kind == "schema" ? match.name : match.schema;
    QVector<quesail::CatalogNode> path;
    auto add = [&](const QString &kind, const QString &name, bool folder) {
        auto node = scope;
        node.kind = kind;
        node.name = name;
        node.expandable = folder;
        path.push_back(std::move(node));
    };
    if (hasDatabase && !scope.database.isEmpty())
        add(quesail::isRedisFamily(driver) ? "redisDatabase" : "database", scope.database, true);
    if (match.kind == "database" || match.kind == "redisDatabase")
        return path;
    if (hasSchema && (!scope.schema.isEmpty() || quesail::isSpanner(driver)))
        add("schema", scope.schema.isEmpty() ? QString("默认 Schema") : scope.schema, true);
    if (match.kind == "schema")
        return path;
    if (match.kind == QLatin1String("querySnippet") || match.kind == QLatin1String("queryLibraryFile")) {
        add(quesail::isMySqlFamily(driver) ? QStringLiteral("querySnippets") : QStringLiteral("queryLibrary"),
            QStringLiteral("查询库"), true);
        add(match.kind, match.name, false);
        path.last().database = match.database;
        path.last().schema = match.schema;
        path.last().key = match.fingerprint;
        return path;
    }

    static const QHash<QString, QPair<QString, QString>> folders {
        {"table", {"tables", "表"}}, {"view", {"views", "视图"}},
        {"materializedView", {"materializedViews", "物化视图"}},
        {"function", {"functions", "函数"}}, {"procedure", {"procedures", "存储过程"}},
        {"index", {"indexes", "索引"}}, {"trigger", {"triggers", "触发器"}},
        {"package", {"packages", "包"}},
        {"sequence", {"sequences", "序列"}}, {"column", {"columns", "字段"}},
        {"event", {"events", "事件"}}, {"type", {"types", "类型"}},
        {"synonym", {"synonyms", "同义词"}}, {"statistic", {"statistics", "统计信息"}}
    };
    auto addFolder = [&](const QString &kind) {
        const auto folder = folders.constFind(kind);
        if (folder != folders.cend())
            add(folder->first, folder->second, true);
    };
    auto addTableGroup = [&](const QString &kind, const QString &name) {
        if (kind != "table")
            return;
        const auto settings = tableSettings.value(NavigationPane::tableSettingsKey(profile.id, scope)).toObject();
        const auto group = settings["members"].toObject().value(name).toString();
        if (!group.isEmpty() && settings["groups"].toArray().contains(group))
            add("tableGroup", group, true);
    };
    if (!match.parent.isEmpty()) {
        const auto parentKind = match.parentKind.isEmpty() ? QString("table") : match.parentKind;
        addFolder(parentKind);
        addTableGroup(parentKind, match.parent);
        add(parentKind, match.parent, false);
    }
    addFolder(match.kind);
    addTableGroup(match.kind, match.name);
    add(driver == DatabaseKind::SQLite && match.kind == "function" ? QString("builtin") : match.kind,
        match.name, match.kind=="package");
    path.last().key = match.fingerprint;
    return path;
}

QTreeWidgetItem *cachedPathChild(QTreeWidgetItem *parent, const quesail::CatalogNode &target) {
    QTreeWidgetItem *candidate = nullptr;
    bool ambiguous = false;
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        const auto data = child->data(0, CatalogRole);
        if (!data.isValid() || child->isHidden())
            continue;
        const auto node = data.value<quesail::CatalogNode>();
        if (node.kind != target.kind)
            continue;
        if (node.kind == "database" || node.kind == "redisDatabase") {
            if (node.database == target.database)
                return child;
        } else if (target.expandable && target.kind != "tableGroup" &&
                   target.kind != "schema" && target.kind != "package") {
            return child;
        } else if (node.name == target.name ||
                   (quesail::isRoutineObject(node.kind) && node.object == target.name)) {
            if (target.key.isEmpty())
                return child;
            auto identity = node.key;
            auto kind = node.kind;
            if (kind == "builtin") {
                kind = "function";
                identity = node.name + ':' + (node.tableProperties.contains("argumentCount") ? node.tableProperties.value("argumentCount").toString() : node.detail.mid(QString("args=").size()).section(" · ",0,0));
            }
            if (!identity.isEmpty() &&
                quesail::metadataObjectFingerprint(kind, node.schema, identity) == target.key)
                return child;
            ambiguous |= candidate != nullptr;
            candidate = child;
        }
    }
    return ambiguous ? nullptr : candidate;
}
}

void NavigationPane::locateCachedItem(QTreeWidgetItem *item) {
    if (!item)
        return;
    const auto id = item->data(0, ProfileRole).toString();
    if (id.isEmpty() || !connectionItem(id))
        return;
    const auto leaf = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (leaf.kind == QLatin1String("querySnippet")) {
        emit snippetRequested(leaf.key);
        return;
    }
    if (leaf.kind == QLatin1String("queryLibraryFile")) {
        emit queryLibraryFileRequested(id, leaf.database, leaf.schema, leaf.key);
        return;
    }
    QVector<quesail::CatalogNode> path;
    for (auto *part = item; part && part->data(0, ProfileRole).toString() == id; part = part->parent()) {
        const auto node = part->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (node.kind != "connection")
            path.prepend(node);
    }
    search_->clear();
    cancelFolderNavigation();
    cachedLocation_ = CachedLocation{id, std::move(path), {}, {}};
    advanceCachedLocation();
    focusTree();
}

void NavigationPane::advanceCachedLocation() {
    if (!cachedLocation_)
        return;
    auto *item = connectionItem(cachedLocation_->profileId);
    if (!item) {
        cachedLocation_.reset();
        emit statusChanged("找不到缓存对象所属的连接");
        return;
    }
    for (auto *parent = item->parent(); parent; parent = parent->parent())
        parent->setExpanded(true);

    for (const auto &step : cachedLocation_->path) {
        const auto loaded = item->data(0, LoadedRole).toBool();
        auto *child = loaded ? cachedPathChild(item, step) : nullptr;
        const auto index = indexFor(item);
        if (!child && item->data(0, CatalogRole).value<quesail::CatalogNode>().expandable &&
            !cachedLocation_->checked.contains(index) &&
            (!loaded || !item->data(0, CatalogTruncatedRole).toBool())) {
            cachedLocation_->waiting = index;
            cachedLocation_->checked.insert(index);
            item->setExpanded(true);
            if (!pendingLoads_.contains(index))
                pendingLoads_ << index;
            scheduleRefresh();
            emit statusChanged("正在打开对象所在的目录…");
            return;
        }
        if (!child) {
            const auto message = item->data(0, CatalogTruncatedRole).toBool()
                ? quesail::trText(QString("目录达到读取上限，未找到 %1")).arg(step.name)
                : quesail::trText(QString("当前目录中找不到缓存节点 %1")).arg(step.name);
            cachedLocation_.reset();
            selectItem(item, true);
            emit statusChanged(message);
            return;
        }
        item->setExpanded(true);
        item = child;
    }
    const auto name = item->text(0);
    cachedLocation_.reset();
    selectItem(item);
    tree_->scrollToItem(item, QAbstractItemView::PositionAtCenter);
    emit statusChanged(quesail::trText(QString("已定位到 %1")).arg(name));
}

void NavigationPane::scheduleCachedSearch() {
    ++cachedSearchRevision_;
    cachedTree_->clear();
    const auto term = search_->text().trimmed();
    tree_->setVisible(term.isEmpty());
    cachedResults_->setVisible(!term.isEmpty());
    cachedSearchDelay_.stop();
    if (term.isEmpty())
        return;
    if (term.size() > 512) {
        cachedResultsTitle_->setText("搜索关键词最多 512 个字符");
        return;
    }
    cachedResultsTitle_->setText("正在搜索元数据缓存…");
    cachedSearchDelay_.start();
}

bool NavigationPane::eventFilter(QObject *watched, QEvent *event) {
    if (watched == search_ && searchBar_ &&
        (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut)) {
        searchBar_->setProperty("searchFocused", event->type() == QEvent::FocusIn);
        if (searchBar_->style()) {
            searchBar_->style()->unpolish(searchBar_);
            searchBar_->style()->polish(searchBar_);
        }
    }
    if (event->type() == QEvent::LanguageChange)
        updateSearchOptionsUi();
    return QWidget::eventFilter(watched, event);
}

NavigationPane::SearchOptions NavigationPane::currentSearchOptions() const {
    SearchOptions options;
    if (optModeExact_ && optModeExact_->isChecked())
        options.matchMode = SearchMatchMode::Exact;
    else if (optModeFuzzy_ && optModeFuzzy_->isChecked())
        options.matchMode = SearchMatchMode::Fuzzy;
    else if (optModeRegex_ && optModeRegex_->isChecked())
        options.matchMode = SearchMatchMode::Regex;
    else if (optModeWildcard_ && optModeWildcard_->isChecked())
        options.matchMode = SearchMatchMode::Wildcard;
    options.currentScopeOnly = optCurrentScope_ && optCurrentScope_->isChecked();
    options.caseSensitive = optCaseSensitive_ && optCaseSensitive_->isChecked();
    auto enableType = [&](QAction *action, SearchObjectType type) {
        if (action && action->isChecked())
            options.objectTypeMask |= static_cast<unsigned int>(type);
    };
    enableType(optTypeConnection_, SearchObjectType::Connection);
    enableType(optTypeDatabaseSchema_, SearchObjectType::DatabaseSchema);
    enableType(optTypeTable_, SearchObjectType::Table);
    enableType(optTypeView_, SearchObjectType::View);
    enableType(optTypeRoutine_, SearchObjectType::Routine);
    enableType(optTypeTrigger_, SearchObjectType::Trigger);
    enableType(optTypeQuery_, SearchObjectType::Query);
    return options;
}

bool NavigationPane::matchesObjectTypeFilter(const QString &kind, const SearchOptions &options) {
    if (!options.hasTypeFilter())
        return true;
    static const QHash<QString, SearchObjectType> kindToType{
        {QStringLiteral("connection"), SearchObjectType::Connection},
        {QStringLiteral("database"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("schema"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("redisDatabase"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("vectorDatabase"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("nebulaSpace"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("cosmosDatabase"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("couchdbDatabase"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("couchbaseBucket"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("k8s_namespace"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("namespace"), SearchObjectType::DatabaseSchema},
        {QStringLiteral("table"), SearchObjectType::Table},
        {QStringLiteral("foreignTable"), SearchObjectType::Table},
        {QStringLiteral("dynamicTable"), SearchObjectType::Table},
        {QStringLiteral("externalTable"), SearchObjectType::Table},
        {QStringLiteral("mongoCollection"), SearchObjectType::Table},
        {QStringLiteral("vectorCollection"), SearchObjectType::Table},
        {QStringLiteral("searchIndex"), SearchObjectType::Table},
        {QStringLiteral("tdStable"), SearchObjectType::Table},
        {QStringLiteral("tdChild"), SearchObjectType::Table},
        {QStringLiteral("cnosStream"), SearchObjectType::Table},
        {QStringLiteral("iotdbDevice"), SearchObjectType::Table},
        {QStringLiteral("streamTable"), SearchObjectType::Table},
        {QStringLiteral("hbaseTable"), SearchObjectType::Table},
        {QStringLiteral("dynamoTable"), SearchObjectType::Table},
        {QStringLiteral("firestoreCollection"), SearchObjectType::Table},
        {QStringLiteral("ravenCollection"), SearchObjectType::Table},
        {QStringLiteral("kylinInternalTable"), SearchObjectType::Table},
        {QStringLiteral("timescaleHypertable"), SearchObjectType::Table},
        {QStringLiteral("view"), SearchObjectType::View},
        {QStringLiteral("materializedView"), SearchObjectType::View},
        {QStringLiteral("indexedView"), SearchObjectType::View},
        {QStringLiteral("streamView"), SearchObjectType::View},
        {QStringLiteral("kylinLogicalView"), SearchObjectType::View},
        {QStringLiteral("function"), SearchObjectType::Routine},
        {QStringLiteral("procedure"), SearchObjectType::Routine},
        {QStringLiteral("builtin"), SearchObjectType::Routine},
        {QStringLiteral("package"), SearchObjectType::Routine},
        {QStringLiteral("packageSpec"), SearchObjectType::Routine},
        {QStringLiteral("packageBody"), SearchObjectType::Routine},
        {QStringLiteral("package_function"), SearchObjectType::Routine},
        {QStringLiteral("package_procedure"), SearchObjectType::Routine},
        {QStringLiteral("trigger"), SearchObjectType::Trigger},
        {QStringLiteral("ddlTrigger"), SearchObjectType::Trigger},
        {QStringLiteral("query"), SearchObjectType::Query},
        {QStringLiteral("querySnippet"), SearchObjectType::Query},
        {QStringLiteral("queryLibraryFile"), SearchObjectType::Query},
        {QStringLiteral("redisQuery"), SearchObjectType::Query},
    };
    const auto it = kindToType.constFind(kind);
    return it != kindToType.cend() &&
           (options.objectTypeMask & static_cast<unsigned int>(*it)) != 0;
}

void NavigationPane::updateSearchOptionsUi() {
    if (!searchOptionsBtn_)
        return;
    const SearchOptions options = currentSearchOptions();
    QStringList fullLabels;
    switch (options.matchMode) {
    case SearchMatchMode::Contains:
        break;
    case SearchMatchMode::Exact:
        fullLabels << quesail::trText(QStringLiteral("精确匹配"));
        break;
    case SearchMatchMode::Fuzzy:
        fullLabels << quesail::trText(QStringLiteral("模糊匹配（子序列）"));
        break;
    case SearchMatchMode::Regex:
        fullLabels << quesail::trText(QStringLiteral("正则匹配"));
        break;
    case SearchMatchMode::Wildcard:
        fullLabels << quesail::trText(QStringLiteral("通配符匹配"));
        break;
    }
    if (options.caseSensitive)
        fullLabels << quesail::trText(QStringLiteral("区分大小写"));
    if (options.currentScopeOnly)
        fullLabels << quesail::trText(QStringLiteral("仅当前库"));
    if (options.objectTypeMask & static_cast<unsigned int>(SearchObjectType::Connection))
        fullLabels << quesail::trText(QStringLiteral("连接"));
    if (options.objectTypeMask & static_cast<unsigned int>(SearchObjectType::DatabaseSchema))
        fullLabels << quesail::trText(QStringLiteral("数据库/模式"));
    if (options.objectTypeMask & static_cast<unsigned int>(SearchObjectType::Table))
        fullLabels << quesail::trText(QStringLiteral("表"));
    if (options.objectTypeMask & static_cast<unsigned int>(SearchObjectType::View))
        fullLabels << quesail::trText(QStringLiteral("视图/物化视图"));
    if (options.objectTypeMask & static_cast<unsigned int>(SearchObjectType::Routine))
        fullLabels << quesail::trText(QStringLiteral("函数/存储过程"));
    if (options.objectTypeMask & static_cast<unsigned int>(SearchObjectType::Trigger))
        fullLabels << quesail::trText(QStringLiteral("触发器"));
    if (options.objectTypeMask & static_cast<unsigned int>(SearchObjectType::Query))
        fullLabels << quesail::trText(QStringLiteral("查询"));
    const bool anyActive = !fullLabels.isEmpty();
    if (!anyActive) {
        searchOptionsBtn_->setToolButtonStyle(Qt::ToolButtonIconOnly);
        searchOptionsBtn_->setText(QString());
        searchOptionsBtn_->setToolTip(quesail::trText(QStringLiteral("搜索匹配选项（当前：包含匹配）")));
    } else {
        searchOptionsBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        searchOptionsBtn_->setText(QString::number(fullLabels.size()));
        searchOptionsBtn_->setToolTip(
            quesail::trText(QStringLiteral("当前搜索选项：%1")).arg(fullLabels.join(QStringLiteral("、"))));
    }
    searchOptionsBtn_->setProperty("optionsActive", anyActive);
    if (optClearAll_)
        optClearAll_->setEnabled(anyActive);
    if (searchOptionsBtn_->style()) {
        searchOptionsBtn_->style()->unpolish(searchOptionsBtn_);
        searchOptionsBtn_->style()->polish(searchOptionsBtn_);
    }
}

bool NavigationPane::matchesSearchScope(const QString &profileId,
                                        const quesail::CachedObjectName &match,
                                        const SearchScope &scope) {
    if (!scope.active())
        return true;
    if (profileId != scope.profileId)
        return false;
    if (!scope.database.isEmpty() && match.database.compare(scope.database, Qt::CaseInsensitive) != 0)
        return false;
    if (!scope.schema.isEmpty() && match.schema.compare(scope.schema, Qt::CaseInsensitive) != 0)
        return false;
    return true;
}

bool NavigationPane::matchesExactObjectName(const QString &candidateName, const QString &term) {
    QString clean = term.trimmed();
    if (clean.startsWith(QLatin1Char('=')))
        clean = clean.mid(1).trimmed();
    return !clean.isEmpty() && candidateName.compare(clean, Qt::CaseInsensitive) == 0;
}

static bool matchesWildcardPatternExpression(const QString &candidateName,
                                             const QString &expression,
                                             bool wholeWord,
                                             Qt::CaseSensitivity cs) {
    const QString trimmed = expression.trimmed();
    if (trimmed.isEmpty())
        return true;

    const QStringList rawTokens = trimmed.split(QRegularExpression(QStringLiteral("[,;]")), Qt::SkipEmptyParts);
    QStringList includes, excludes;
    for (const QString &raw : rawTokens) {
        const QString tok = raw.trimmed();
        if (tok.isEmpty())
            continue;
        if (tok.startsWith(QLatin1Char('!'))) {
            const QString ex = tok.mid(1).trimmed();
            if (!ex.isEmpty())
                excludes.append(ex);
        } else {
            includes.append(tok);
        }
    }
    if (includes.isEmpty() && excludes.isEmpty())
        return true;

    const auto matchSingle = [wholeWord, cs](const QString &name, const QString &pattern) -> bool {
        if (pattern.startsWith(QLatin1Char('='))) {
            const QString exact = pattern.mid(1).trimmed();
            return !exact.isEmpty() && name.compare(exact, cs) == 0;
        }
        if (pattern.contains(QLatin1Char('*')) || pattern.contains(QLatin1Char('?'))) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QRegularExpression full = QRegularExpression::fromWildcard(pattern, cs);
#else
            const QRegularExpression full(
                QRegularExpression::wildcardToRegularExpression(pattern),
                cs == Qt::CaseSensitive ? QRegularExpression::NoPatternOption
                                        : QRegularExpression::CaseInsensitiveOption);
#endif
            return full.match(name).hasMatch();
        }
        if (wholeWord)
            return name.compare(pattern, cs) == 0;
        return name.contains(pattern, cs);
    };

    for (const QString &ex : excludes) {
        if (matchSingle(candidateName, ex))
            return false;
    }
    if (includes.isEmpty())
        return true;
    for (const QString &inc : includes) {
        if (matchSingle(candidateName, inc))
            return true;
    }
    return false;
}

bool NavigationPane::matchesObjectFilterPattern(const QString &candidateName,
                                                const QString &expression,
                                                bool wholeWord) {
    return matchesWildcardPatternExpression(candidateName, expression, wholeWord, Qt::CaseInsensitive);
}

NavigationPane::SearchMatchResult NavigationPane::matchObjectName(const QString &candidateName,
                                                                   const QString &term,
                                                                   const SearchOptions &options,
                                                                   QString *regexError) {
    if (regexError)
        regexError->clear();
    const QString clean = term.trimmed();
    if (clean.isEmpty())
        return {true, 0, {}};
    if (candidateName.isEmpty())
        return {};
    const Qt::CaseSensitivity cs = options.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

    switch (options.matchMode) {
    case SearchMatchMode::Exact: {
        QString exactTerm = clean;
        if (exactTerm.startsWith(QLatin1Char('=')))
            exactTerm = exactTerm.mid(1).trimmed();
        if (exactTerm.isEmpty() || candidateName.compare(exactTerm, cs) != 0)
            return {};
        const int score = 100000 + (candidateName == exactTerm ? 100 : 0);
        return {true, score, {QPoint(0, int(candidateName.size()))}};
    }
    case SearchMatchMode::Fuzzy: {
        if (!options.caseSensitive) {
            const auto fuzzy = quesail::fuzzyMatchObjectName(clean, candidateName);
            return {fuzzy.matched, fuzzy.score, fuzzy.ranges};
        }
        if (clean.size() > candidateName.size())
            return {};
        if (candidateName == clean)
            return {true, 100100, {QPoint(0, int(candidateName.size()))}};
        const auto collectLiteralRanges = [&]() {
            QVector<QPoint> ranges;
            int pos = 0;
            while ((pos = candidateName.indexOf(clean, pos, Qt::CaseSensitive)) >= 0) {
                ranges.push_back(QPoint(pos, int(clean.size())));
                pos += int(clean.size());
            }
            return ranges;
        };
        if (candidateName.startsWith(clean, Qt::CaseSensitive)) {
            return {true, std::max(70000, 80000 - std::min(int(candidateName.size() - clean.size()), 5000)),
                    collectLiteralRanges()};
        }
        if (const int idx = candidateName.indexOf(clean, 0, Qt::CaseSensitive); idx >= 0) {
            return {true, std::max(30000, 45000 - idx), collectLiteralRanges()};
        }
        QVector<int> positions;
        positions.reserve(clean.size());
        int qi = 0;
        for (int i = 0; i < candidateName.size() && qi < clean.size(); ++i) {
            if (candidateName.at(i) == clean.at(qi)) {
                positions.push_back(i);
                ++qi;
            }
        }
        if (qi < clean.size())
            return {};
        QVector<QPoint> ranges;
        int start = positions.first();
        int len = 1;
        for (int i = 1; i < positions.size(); ++i) {
            if (positions[i] == start + len) {
                ++len;
            } else {
                ranges.push_back(QPoint(start, len));
                start = positions[i];
                len = 1;
            }
        }
        ranges.push_back(QPoint(start, len));
        const int span = positions.last() - positions.first() + 1;
        return {true, std::max(1000, 20000 - span * 10 - positions.first()), std::move(ranges)};
    }
    case SearchMatchMode::Regex: {
        const QRegularExpression re(clean,
            options.caseSensitive ? QRegularExpression::NoPatternOption
                                  : QRegularExpression::CaseInsensitiveOption);
        if (!re.isValid()) {
            if (regexError)
                *regexError = re.errorString();
            return {};
        }
        QVector<QPoint> ranges;
        auto it = re.globalMatch(candidateName);
        int firstStart = -1;
        while (it.hasNext()) {
            const auto match = it.next();
            const int start = int(match.capturedStart());
            const int len = int(match.capturedLength());
            if (len > 0) {
                if (firstStart < 0)
                    firstStart = start;
                ranges.push_back(QPoint(start, len));
            }
        }
        if (ranges.isEmpty()) {
            if (!re.match(candidateName).hasMatch())
                return {};
            firstStart = 0;
        }
        const bool fullMatch = ranges.size() == 1 && ranges.first() == QPoint(0, int(candidateName.size()));
        const int score = fullMatch ? 95000 : std::max(40000, 75000 - firstStart * 10 - int(candidateName.size()));
        return {true, score, std::move(ranges)};
    }
    case SearchMatchMode::Wildcard: {
        if (!matchesWildcardPatternExpression(candidateName, clean, false, cs))
            return {};
        const int len = int(candidateName.size());
        return {true, 900, len > 0 ? QVector<QPoint>{QPoint(0, len)} : QVector<QPoint>{}};
    }
    case SearchMatchMode::Contains:
    default: {
        if (clean.startsWith(QLatin1Char('='))) {
            SearchOptions exactOpt = options;
            exactOpt.matchMode = SearchMatchMode::Exact;
            return matchObjectName(candidateName, clean.mid(1), exactOpt);
        }
        QVector<QPoint> ranges;
        int pos = 0;
        while ((pos = candidateName.indexOf(clean, pos, cs)) >= 0) {
            ranges.push_back(QPoint(pos, int(clean.size())));
            pos += int(clean.size());
        }
        if (ranges.isEmpty())
            return {};
        const bool isExact = candidateName.size() == clean.size();
        const bool isPrefix = ranges.first().x() == 0;
        const int base = isExact ? 100000 : (isPrefix ? 80000 : 50000 - ranges.first().x() * 10);
        const int caseBonus = candidateName.mid(ranges.first().x(), clean.size()) == clean ? 50 : 0;
        return {true, std::max(1000, base + caseBonus - std::min(int(candidateName.size() - clean.size()), 1000)),
                std::move(ranges)};
    }
    }
}

NavigationPane::SearchScope NavigationPane::currentSearchScope() const {
    SearchScope scope;
    for (auto *item = tree_ ? tree_->currentItem() : nullptr; item; item = item->parent()) {
        const QString id = item->data(0, ProfileRole).toString();
        const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (scope.schema.isEmpty()) {
            if (!node.schema.isEmpty())
                scope.schema = node.schema;
            else if (node.kind == QLatin1String("schema") && !node.name.isEmpty())
                scope.schema = node.name;
        }
        if (scope.database.isEmpty()) {
            if (!node.database.isEmpty())
                scope.database = node.database;
            else if (node.kind == QLatin1String("database") && !node.name.isEmpty())
                scope.database = node.name;
        }
        if (!id.isEmpty()) {
            scope.profileId = id;
            break;
        }
    }
    return scope;
}

void NavigationPane::searchCachedObjects() {
    const auto rawTerm = search_->text().trimmed();
    SearchOptions options = currentSearchOptions();
    QString term = rawTerm;
    if (options.matchMode == SearchMatchMode::Contains && rawTerm.startsWith(QLatin1Char('='))) {
        options.matchMode = SearchMatchMode::Exact;
        term = rawTerm.mid(1).trimmed();
    } else if (options.matchMode == SearchMatchMode::Exact && rawTerm.startsWith(QLatin1Char('='))) {
        term = rawTerm.mid(1).trimmed();
    }
    if (cachedSearchRunning_ || term.isEmpty() || term.size() > 512)
        return;
    if (options.matchMode == SearchMatchMode::Regex) {
        const QRegularExpression check(term,
            options.caseSensitive ? QRegularExpression::NoPatternOption
                                  : QRegularExpression::CaseInsensitiveOption);
        if (!check.isValid()) {
            cachedResultsTitle_->setText(
                quesail::trText(QStringLiteral("正则表达式无效：%1")).arg(check.errorString()));
            return;
        }
    }
    const SearchScope scope = options.currentScopeOnly ? currentSearchScope() : SearchScope{};
    const QString workspace = QFileInfo(metadataPath_).absolutePath();
    struct NamespaceEntry {
        QString kind;
        QString database;
        QString schema;
        QString name;
    };
    struct Connection {
        QString id, name, defaultDatabase, identity;
        quesail::DatabaseKind driver;
        QVector<NamespaceEntry> liveNamespaces;
    };
    auto collectLiveNamespaces = [this](const QString &profileId) {
        QVector<NamespaceEntry> entries;
        QTreeWidgetItem *rootItem = connectionItem(profileId);
        if (!rootItem)
            return entries;
        QVector<QTreeWidgetItem *> stack;
        for (int i = 0; i < rootItem->childCount(); ++i)
            stack.push_back(rootItem->child(i));
        while (!stack.isEmpty()) {
            QTreeWidgetItem *item = stack.takeLast();
            if (!item || item->isHidden())
                continue;
            const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
            const bool isNs = node.kind == QLatin1String("database") ||
                              node.kind == QLatin1String("redisDatabase") ||
                              node.kind == QLatin1String("schema") ||
                              node.kind == QLatin1String("nebulaSpace") ||
                              node.kind == QLatin1String("vectorDatabase");
            if (!isNs)
                continue;
            const QString db = (node.kind == QLatin1String("database") || node.kind == QLatin1String("redisDatabase"))
                ? (node.database.isEmpty() ? node.name : node.database)
                : node.database;
            const QString sc = node.kind == QLatin1String("schema")
                ? (node.schema.isEmpty() ? node.name : node.schema)
                : node.schema;
            entries.push_back({node.kind, db, sc, node.name});
            if (node.kind == QLatin1String("database") || node.kind == QLatin1String("redisDatabase")) {
                for (int i = 0; i < item->childCount(); ++i)
                    stack.push_back(item->child(i));
            }
        }
        return entries;
    };
    QVector<Connection> connections;
    for (const auto &profile : profiles_) {
        if (scope.active() && profile.id != scope.profileId)
            continue;
        connections.push_back({profile.id, profile.name, profile.database,
                               quesail::metadataIdentity(profile), profile.driver,
                               collectLiveNamespaces(profile.id)});
    }

    constexpr int displayLimit = 200;
    struct ScoredCachedMatch {
        quesail::CachedObjectName match;
        int score = 0;
        QVector<QPoint> ranges;
    };
    using Matches = QVector<QPair<QString, QVector<ScoredCachedMatch>>>;
    cachedSearchRunning_ = true;
    const auto revision = cachedSearchRevision_;
    runDatabaseJob(this, [path = metadataPath_, workspace, term, options, scope, settings = objectNavigation_,
                          snippets = snippets_, connections = std::move(connections)] {
        quesail::MetadataStore store(path);
        const bool supportsQualified = options.matchMode != SearchMatchMode::Regex &&
                                       options.matchMode != SearchMatchMode::Wildcard;
        const int lastDot = supportsQualified ? term.lastIndexOf(QLatin1Char('.')) : -1;
        const bool qualified = lastDot >= 0;
        const QString beforeDot = qualified ? term.left(lastDot).trimmed() : QString();
        const QString afterDot = qualified ? term.mid(lastDot + 1).trimmed() : QString();
        const QString matchTerm = (qualified && !afterDot.isEmpty()) ? afterDot : term;

        const auto isVisible = [&](const Connection &connection, const quesail::CachedObjectName &match) {
            if (!settings.showColumns && match.kind == QLatin1String("column"))
                return false;
            if (match.kind == QLatin1String("connection") ||
                match.kind == QLatin1String("querySnippet") ||
                match.kind == QLatin1String("queryLibraryFile"))
                return true;
            if (!settings.showSystemObjects &&
                quesail::isSystemCatalogNode(connection.driver, {match.kind, match.name,
                    match.database, match.schema, match.parent.isEmpty() ? match.name : match.parent}))
                return false;
            return true;
        };

        const auto matchesQualifier = [&](const quesail::CachedObjectName &match) {
            if (!qualified || beforeDot.isEmpty())
                return true;
            const Qt::CaseSensitivity cs = options.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
            auto matchPart = [&](const QString &value) {
                if (value.isEmpty())
                    return false;
                return value.contains(beforeDot, cs) ||
                       quesail::fuzzyMatchObjectName(beforeDot, value).matched;
            };
            if (matchPart(match.schema) || matchPart(match.database) || matchPart(match.parent))
                return true;
            if (!match.database.isEmpty() && !match.schema.isEmpty() &&
                matchPart(match.database + QLatin1Char('.') + match.schema))
                return true;
            if (!match.schema.isEmpty() && !match.parent.isEmpty() &&
                matchPart(match.schema + QLatin1Char('.') + match.parent))
                return true;
            if (!match.database.isEmpty() && !match.schema.isEmpty() && !match.parent.isEmpty() &&
                matchPart(match.database + QLatin1Char('.') + match.schema + QLatin1Char('.') + match.parent))
                return true;
            return false;
        };

        const auto dedupKey = [](const quesail::CachedObjectName &match) {
            const QChar sep(0x1f);
            return match.database + sep + match.schema + sep + match.kind + sep +
                   match.name + sep + match.parent + sep + match.parentKind + sep + match.fingerprint;
        };

        const auto buildSubsequenceLikePattern = [](const QString &needle) {
            QString pattern(1, QLatin1Char('%'));
            int asciiCount = 0;
            for (const QChar ch : needle) {
                if (ch.unicode() < 128) {
                    if (ch == QLatin1Char('\\') || ch == QLatin1Char('%') || ch == QLatin1Char('_'))
                        pattern.append(QLatin1Char('\\'));
                    pattern.append(ch);
                    pattern.append(QLatin1Char('%'));
                    if (++asciiCount >= 16)
                        break;
                }
            }
            return pattern;
        };

        const auto buildSubstringLikePattern = [](const QString &needle) {
            QString pattern(1, QLatin1Char('%'));
            for (const QChar ch : needle) {
                if (ch == QLatin1Char('\\') || ch == QLatin1Char('%') || ch == QLatin1Char('_'))
                    pattern.append(QLatin1Char('\\'));
                pattern.append(ch);
            }
            pattern.append(QLatin1Char('%'));
            return pattern;
        };

        sqlite3 *rawDb = nullptr;
        const QByteArray encodedPath = QFile::encodeName(path);
        const int openRc = sqlite3_open_v2(encodedPath.constData(), &rawDb,
                                           SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> readDb(
            openRc == SQLITE_OK ? rawDb : nullptr, &sqlite3_close);
        if (openRc != SQLITE_OK && rawDb)
            sqlite3_close(rawDb);
        if (readDb)
            sqlite3_busy_timeout(readDb.get(), 2000);

        struct StmtGuard {
            sqlite3_stmt *stmt = nullptr;
            ~StmtGuard() {
                if (stmt)
                    sqlite3_finalize(stmt);
            }
        };

        const auto readText = [](sqlite3_stmt *stmt, int col) {
            const auto *raw = reinterpret_cast<const char *>(sqlite3_column_text(stmt, col));
            const int bytes = sqlite3_column_bytes(stmt, col);
            return (raw && bytes > 0 && bytes <= 65536) ? QString::fromUtf8(raw, bytes) : QString();
        };

        const auto bindText = [](sqlite3_stmt *stmt, int idx, const QString &value) {
            const QByteArray utf8 = value.toUtf8();
            sqlite3_bind_text(stmt, idx, utf8.constData(), utf8.size(), SQLITE_TRANSIENT);
        };

        struct RankedMatch {
            int connectionIndex = 0;
            quesail::CachedObjectName match;
            int score = 0;
            QVector<QPoint> ranges;
        };
        QVector<RankedMatch> ranked;

        QString likePattern = QStringLiteral("%");
        if (options.matchMode == SearchMatchMode::Contains)
            likePattern = buildSubstringLikePattern(matchTerm);
        else if (options.matchMode == SearchMatchMode::Fuzzy)
            likePattern = buildSubsequenceLikePattern(matchTerm);
        const bool runCandidateSql = readDb && !(qualified && afterDot.isEmpty());
        const bool useStoreLiteral = !options.hasTypeFilter() &&
                                     (options.matchMode == SearchMatchMode::Contains ||
                                      options.matchMode == SearchMatchMode::Exact);
        const bool scopedDatabase = scope.active() && !scope.database.isEmpty();

        QByteArray kindFilterSql;
        bool needObjectTableSql = true;
        if (options.hasTypeFilter()) {
            QStringList kindLiterals;
            if (options.includesType(SearchObjectType::DatabaseSchema)) {
                kindLiterals << QStringLiteral("'database'") << QStringLiteral("'schema'")
                             << QStringLiteral("'redisDatabase'") << QStringLiteral("'vectorDatabase'")
                             << QStringLiteral("'nebulaSpace'") << QStringLiteral("'cosmosDatabase'")
                             << QStringLiteral("'couchdbDatabase'") << QStringLiteral("'couchbaseBucket'")
                             << QStringLiteral("'k8s_namespace'") << QStringLiteral("'namespace'");
            }
            if (options.includesType(SearchObjectType::Table)) {
                kindLiterals << QStringLiteral("'table'") << QStringLiteral("'foreignTable'")
                             << QStringLiteral("'dynamicTable'") << QStringLiteral("'externalTable'")
                             << QStringLiteral("'mongoCollection'") << QStringLiteral("'vectorCollection'")
                             << QStringLiteral("'searchIndex'") << QStringLiteral("'tdStable'")
                             << QStringLiteral("'tdChild'") << QStringLiteral("'cnosStream'")
                             << QStringLiteral("'iotdbDevice'") << QStringLiteral("'streamTable'")
                             << QStringLiteral("'hbaseTable'") << QStringLiteral("'dynamoTable'")
                             << QStringLiteral("'firestoreCollection'") << QStringLiteral("'ravenCollection'")
                             << QStringLiteral("'kylinInternalTable'") << QStringLiteral("'timescaleHypertable'");
            }
            if (options.includesType(SearchObjectType::View)) {
                kindLiterals << QStringLiteral("'view'") << QStringLiteral("'materializedView'")
                             << QStringLiteral("'indexedView'") << QStringLiteral("'streamView'")
                             << QStringLiteral("'kylinLogicalView'");
            }
            if (options.includesType(SearchObjectType::Routine)) {
                kindLiterals << QStringLiteral("'function'") << QStringLiteral("'procedure'")
                             << QStringLiteral("'builtin'") << QStringLiteral("'package'")
                             << QStringLiteral("'packageSpec'") << QStringLiteral("'packageBody'")
                             << QStringLiteral("'package_function'") << QStringLiteral("'package_procedure'");
            }
            if (options.includesType(SearchObjectType::Trigger)) {
                kindLiterals << QStringLiteral("'trigger'") << QStringLiteral("'ddlTrigger'");
            }
            needObjectTableSql = !kindLiterals.isEmpty();
            if (needObjectTableSql) {
                kindFilterSql = QByteArray(" AND o.kind IN (") +
                                kindLiterals.join(QLatin1Char(',')).toUtf8() + QByteArray(")");
            }
        }

        for (int ci = 0; ci < connections.size(); ++ci) {
            const auto &connection = connections[ci];
            QSet<QString> seen;

            auto consider = [&](quesail::CachedObjectName match, bool fromStore) {
                if (!NavigationPane::matchesObjectTypeFilter(match.kind, options) ||
                    !isVisible(connection, match) ||
                    !matchesSearchScope(connection.id, match, scope))
                    return;
                const QString key = dedupKey(match);
                if (seen.contains(key))
                    return;
                seen.insert(key);

                if (match.kind == QLatin1String("connection")) {
                    const auto matched = NavigationPane::matchObjectName(match.name, term, options);
                    if (matched.matched)
                        ranked.push_back({ci, std::move(match), matched.score, matched.ranges});
                    return;
                }
                if (qualified && afterDot.isEmpty()) {
                    ranked.push_back({ci, std::move(match), 1, {}});
                    return;
                }
                const auto matched = NavigationPane::matchObjectName(match.name, matchTerm, options);
                if (!matched.matched) {
                    if (qualified && fromStore)
                        ranked.push_back({ci, std::move(match), 1, {}});
                    return;
                }
                if (qualified && !fromStore && !matchesQualifier(match))
                    return;
                ranked.push_back({ci, std::move(match), matched.score, matched.ranges});
            };

            if (options.includesType(SearchObjectType::Connection) &&
                (!scope.active() || (scope.database.isEmpty() && scope.schema.isEmpty()))) {
                consider({{}, {}, QStringLiteral("connection"), connection.name, {}, {}, {}}, false);
            }

            if (options.includesType(SearchObjectType::DatabaseSchema)) {
                for (const auto &ns : connection.liveNamespaces)
                    consider({ns.database, ns.schema, ns.kind, ns.name, {}, {}, {}}, false);
            }

            QVector<QPair<QString, QString>> queryScopes;
            QSet<QString> seenQueryScopes;
            auto addQueryScope = [&](const QString &db, const QString &sc) {
                const QString k = db + QChar(0x1f) + sc;
                if (seenQueryScopes.contains(k))
                    return;
                seenQueryScopes.insert(k);
                queryScopes.push_back({db, sc});
            };
            if (options.includesType(SearchObjectType::Query)) {
                addQueryScope(QString(), QString());
                if (!connection.defaultDatabase.isEmpty())
                    addQueryScope(connection.defaultDatabase, QString());
                for (const auto &ns : connection.liveNamespaces)
                    addQueryScope(ns.database, ns.schema);
                for (const auto &file : snippets.files) {
                    if (file.profileId == connection.id)
                        addQueryScope(file.database, file.schema);
                }
            }

            if (readDb &&
                (options.includesType(SearchObjectType::DatabaseSchema) ||
                 options.includesType(SearchObjectType::Query))) {
                StmtGuard scopeQuery;
                const QByteArray scopeSql =
                    "SELECT DISTINCT database_name, schema_name FROM scopes"
                    " WHERE profile_id=?1 AND identity=?2 AND invalidated=0";
                if (sqlite3_prepare_v2(readDb.get(), scopeSql.constData(), -1, &scopeQuery.stmt, nullptr) == SQLITE_OK) {
                    bindText(scopeQuery.stmt, 1, connection.id);
                    bindText(scopeQuery.stmt, 2, connection.identity);
                    while (sqlite3_step(scopeQuery.stmt) == SQLITE_ROW) {
                        const QString db = readText(scopeQuery.stmt, 0);
                        const QString sc = readText(scopeQuery.stmt, 1);
                        if (options.includesType(SearchObjectType::DatabaseSchema)) {
                            if (!db.isEmpty()) {
                                const QString dbKind = quesail::isRedisFamily(connection.driver)
                                    ? QStringLiteral("redisDatabase")
                                    : QStringLiteral("database");
                                consider({db, QString(), dbKind, db, {}, {}, {}}, false);
                            }
                            if (!sc.isEmpty())
                                consider({db, sc, QStringLiteral("schema"), sc, {}, {}, {}}, false);
                        }
                        if (options.includesType(SearchObjectType::Query))
                            addQueryScope(db, sc);
                    }
                }
            }

            if (options.includesType(SearchObjectType::Query)) {
                for (const auto &s : snippets.snippets) {
                    if (!s.archived && s.profileId == connection.id) {
                        consider({s.database, QString(), QStringLiteral("querySnippet"),
                                  s.name, QString(), QString(), s.id}, false);
                    }
                }
                for (const auto &qs : queryScopes) {
                    const QString db = connection.driver == quesail::DatabaseKind::SQLite
                        ? QString() : qs.first;
                    const QString sc = connection.driver == quesail::DatabaseKind::SQLite
                        ? QString() : qs.second;
                    const auto entries = quesail::listIndexedQueriesForScope(workspace, path, {connection.id, db, sc}, snippets.files);
                    for (const auto &e : entries)
                        consider({db, sc, QStringLiteral("queryLibraryFile"), e.name, QString(), QString(), e.name + QStringLiteral(".sql")}, false);
                }
            }

            if (useStoreLiteral) {
                for (auto &match : store.searchObjectNames(connection.id, connection.identity, term, displayLimit + 1))
                    consider(std::move(match), true);
            }

            if (runCandidateSql) {
                const bool exactSql = options.matchMode == SearchMatchMode::Exact;
                const bool broadScan = options.matchMode == SearchMatchMode::Regex ||
                                       options.matchMode == SearchMatchMode::Wildcard;
                auto runQuery = [&](const QByteArray &sql) {
                    StmtGuard query;
                    if (sqlite3_prepare_v2(readDb.get(), sql.constData(), -1, &query.stmt, nullptr) != SQLITE_OK)
                        return;
                    bindText(query.stmt, 1, connection.id);
                    bindText(query.stmt, 2, connection.identity);
                    bindText(query.stmt, 3, exactSql ? matchTerm : likePattern);
                    if (scopedDatabase)
                        bindText(query.stmt, 4, scope.database);
                    while (sqlite3_step(query.stmt) == SQLITE_ROW) {
                        quesail::CachedObjectName item{
                            readText(query.stmt, 0), readText(query.stmt, 1),
                            readText(query.stmt, 2), readText(query.stmt, 3),
                            readText(query.stmt, 4), readText(query.stmt, 5),
                            readText(query.stmt, 6)
                        };
                        consider(std::move(item), false);
                    }
                };
                if (needObjectTableSql) {
                    QByteArray objectSql =
                        "SELECT CASE o.kind WHEN 'database' THEN o.name ELSE o.database_name END,"
                        " CASE o.kind WHEN 'schema' THEN o.name ELSE o.schema_name END,"
                        " o.kind, o.name,"
                        " CASE WHEN o.kind IN ('index','trigger') THEN o.type ELSE '' END,"
                        " '',"
                        " CASE WHEN o.kind IN ('function','procedure') THEN o.object_key ELSE '' END"
                        " FROM scopes s JOIN objects o ON o.scope=s.cache_key"
                        " WHERE s.profile_id=?1 AND s.identity=?2 AND s.invalidated=0";
                    objectSql += kindFilterSql;
                    objectSql += exactSql ? " AND LOWER(o.name) = LOWER(?3)"
                                          : " AND o.name LIKE ?3 ESCAPE '\\'";
                    if (scopedDatabase)
                        objectSql += " AND LOWER(CASE o.kind WHEN 'database' THEN o.name ELSE o.database_name END) = LOWER(?4)";
                    objectSql += broadScan ? " LIMIT 10000" : " LIMIT 4000";
                    runQuery(objectSql);
                }

                if (settings.showColumns && !options.hasTypeFilter()) {
                    QByteArray columnSql =
                        "SELECT o.database_name, o.schema_name, 'column', m.name, o.name, o.kind, ''"
                        " FROM scopes s"
                        " JOIN objects o ON o.scope=s.cache_key"
                        " JOIN members m ON m.scope=o.scope AND m.object_key=o.object_key"
                        " WHERE s.profile_id=?1 AND s.identity=?2 AND s.invalidated=0"
                        " AND o.kind IN ('table','view','materializedView')";
                    columnSql += exactSql ? " AND LOWER(m.name) = LOWER(?3)"
                                          : " AND m.name LIKE ?3 ESCAPE '\\'";
                    if (scopedDatabase)
                        columnSql += " AND LOWER(o.database_name) = LOWER(?4)";
                    columnSql += broadScan ? " LIMIT 10000" : " LIMIT 4000";
                    runQuery(columnSql);
                }
            }
        }

        std::sort(ranked.begin(), ranked.end(), [](const RankedMatch &a, const RankedMatch &b) {
            if (a.score != b.score)
                return a.score > b.score;
            if (a.connectionIndex != b.connectionIndex)
                return a.connectionIndex < b.connectionIndex;
            const int nameCmp = a.match.name.compare(b.match.name, Qt::CaseInsensitive);
            if (nameCmp != 0)
                return nameCmp < 0;
            if (a.match.name != b.match.name)
                return a.match.name < b.match.name;
            return std::tie(a.match.database, a.match.schema, a.match.kind,
                            a.match.parent, a.match.parentKind, a.match.fingerprint) <
                   std::tie(b.match.database, b.match.schema, b.match.kind,
                            b.match.parent, b.match.parentKind, b.match.fingerprint);
        });

        if (ranked.size() > displayLimit + 1)
            ranked.resize(displayLimit + 1);

        QHash<int, int> groupSlot;
        Matches result;
        for (auto &item : ranked) {
            auto it = groupSlot.constFind(item.connectionIndex);
            int slot = -1;
            if (it == groupSlot.cend()) {
                slot = result.size();
                groupSlot.insert(item.connectionIndex, slot);
                result.push_back({connections[item.connectionIndex].id, {}});
            } else {
                slot = *it;
            }
            result[slot].second.push_back({std::move(item.match), item.score, std::move(item.ranges)});
        }
        return result;
    }, [this, revision, term, options](std::optional<Matches> result, const QString &) {
        cachedSearchRunning_ = false;
        if (revision != cachedSearchRevision_) {
            if (!cachedSearchDelay_.isActive())
                searchCachedObjects();
            return;
        }
        if (!result) {
            cachedResultsTitle_->setText("无法读取本地元数据缓存");
            return;
        }

        const bool supportsQualified = options.matchMode != SearchMatchMode::Regex &&
                                       options.matchMode != SearchMatchMode::Wildcard;
        const int lastDot = supportsQualified ? term.lastIndexOf(QLatin1Char('.')) : -1;
        const QString afterDot = lastDot >= 0 ? term.mid(lastDot + 1).trimmed() : QString();
        const QString matchTerm = (lastDot >= 0 && !afterDot.isEmpty()) ? afterDot : term;

        const auto root = cachedTree_->invisibleRootItem();
        int count = 0;
        bool more = false;
        for (const auto &entry : *result) {
            if (count == displayLimit) {
                more = true;
                break;
            }
            auto *connection = connectionItem(entry.first);
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&](const auto &p) { return p.id == entry.first; });
            if (!connection || profile == profiles_.cend())
                continue;
            auto *parent = root;
            if (auto *group = connection->parent()) {
                const auto id = group->data(0, GroupRole);
                for (int i = 0; i < root->childCount(); ++i)
                    if (root->child(i)->data(0, GroupRole) == id) {
                        parent = root->child(i);
                        break;
                    }
                if (parent == root) {
                    parent = new QTreeWidgetItem(root, {group->text(0)});
                    parent->setData(0, GroupRole, id);
                    parent->setIcon(0, group->icon(0));
                }
                parent->setExpanded(true);
            }
            auto *branch = new QTreeWidgetItem(parent, {connection->text(0)});
            branch->setIcon(0, connection->icon(0));
            branch->setData(0, DatabaseArtworkRole, true);
            branch->setData(0, ProfileRole, entry.first);
            branch->setData(0, CatalogRole, connection->data(0, CatalogRole));
            for (const auto &scored : entry.second) {
                const auto &match = scored.match;
                if (count == displayLimit) {
                    more = true;
                    break;
                }
                auto *cursor = branch;
                for (const auto &step : cachedObjectPath(*profile, match, tableSettings_)) {
                    QTreeWidgetItem *child = nullptr;
                    for (int i = 0; i < cursor->childCount(); ++i) {
                        auto *existing = cursor->child(i);
                        const auto node = existing->data(0, CatalogRole).value<quesail::CatalogNode>();
                        if (node.kind == step.kind && node.name == step.name && node.key == step.key) {
                            child = existing;
                            break;
                        }
                    }
                    if (!child) {
                        child = new QTreeWidgetItem(cursor, {step.name});
                        child->setData(0, CatalogRole, QVariant::fromValue(step));
                        child->setData(0, ProfileRole, entry.first);
                        if (step.kind != "column")
                            child->setIcon(0, navigationObjectIcon(step.kind, step.expandable));
                    }
                    cursor->setExpanded(true);
                    cursor = child;
                }
                const auto name = cursor->text(0);
                const QVector<QPoint> ranges = (name == match.name)
                    ? scored.ranges
                    : NavigationPane::matchObjectName(name, matchTerm, options).ranges;
                QVariantList highlights;
                highlights.reserve(ranges.size());
                for (const QPoint &range : ranges)
                    highlights << range;
                if (!highlights.isEmpty())
                    cursor->setData(0, quesail::ui::searchHighlightRole, highlights);
                auto font = cursor->font(0);
                font.setBold(true);
                cursor->setFont(0, font);
                cursor->setToolTip(0, "来自本地元数据缓存，双击定位到导航树");
                ++count;
            }
            if (more)
                break;
        }
        cachedResultsTitle_->setText(!count ? QString("缓存中没有匹配的对象")
            : quesail::trText(QString("元数据缓存 · %1%2 项")).arg(count).arg(more ? "+" : ""));
    });
}

void NavigationPane::setSnippetLibrary(quesail::QuerySnippetLibrary library) {
    snippets_ = std::move(library);
    refreshQueryLibraryTree();
}
void NavigationPane::refreshQueryLibraryTree() {
    if (menuOpen_) { snippetRefreshPending_ = true; return; }
    refreshSnippetNodes();
}
void NavigationPane::renderSnippetChildren(QTreeWidgetItem *parent, const QString &groupId) {
    const auto profile = parent->data(0,ProfileRole).toString();
    const auto context = parent->data(0,CatalogRole).value<quesail::CatalogNode>();
    const auto connection = std::find_if(profiles_.cbegin(), profiles_.cend(),
        [&](const auto& candidate) { return candidate.id == profile; });
    const bool sqlite = connection != profiles_.cend() && connection->driver == quesail::DatabaseKind::SQLite;
    const auto database = sqlite ? QString{} : context.database;
    const auto schema = sqlite ? QString{} : context.schema;
    for (const auto &g : snippets_.groups) if (g.profileId == profile && g.database == database && g.parentId == groupId) {
        quesail::CatalogNode node;
        node.kind = "snippetGroup"; node.name = g.name; node.key = g.id; node.database = database;
        node.schema = schema; node.expandable = true;
        addCatalogItem(parent,profile,node);
    }
    for (const auto &s : snippets_.snippets) if (!s.archived && s.profileId == profile && s.database == context.database && s.groupId == groupId) {
        quesail::CatalogNode node;
        node.expandable = false; node.kind = "querySnippet"; node.name = s.name; node.key = s.id; node.database = context.database; node.detail = s.description;
        addCatalogItem(parent,profile,node);
    }
    for (const auto &entry : quesail::listIndexedQueriesForScope(QFileInfo(metadataPath_).absolutePath(), metadataPath_, {profile, database, schema}, snippets_.files)) {
        if (entry.groupId != groupId) continue;
        quesail::CatalogNode node;
        node.kind = "queryLibraryFile"; node.name = entry.name; node.key = entry.name + ".sql";
        node.database = database; node.schema = schema; node.expandable = false;
        addCatalogItem(parent, profile, node);
    }
}
void NavigationPane::refreshSnippetNodes() {
    snippetRefreshPending_ = false;
    QSet<QString> expanded;
    QString selected;
    if (tree_->currentItem()) selected = tree_->currentItem()->data(0,CatalogRole).value<quesail::CatalogNode>().key;
    QVector<QTreeWidgetItem*> roots, databases;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        const auto node = (*it)->data(0,CatalogRole).value<quesail::CatalogNode>();
        if (node.kind == "snippetGroup" && (*it)->isExpanded()) expanded.insert(node.key);
        if (node.kind == "querySnippets" || node.kind == "queryLibrary") roots << *it;
        if (node.kind == "database" && (*it)->data(0,LoadedRole).toBool()) {
            const auto id = (*it)->data(0,ProfileRole).toString();
            if (std::any_of(profiles_.cbegin(),profiles_.cend(),[&](const auto &p){return p.id==id && quesail::isMySqlFamily(p.driver);}))
                databases << *it;
        }
    }
    for (auto *database : databases) {
        bool exists = false;
        for (int i=0;i<database->childCount();++i)
            exists = exists || database->child(i)->data(0,CatalogRole).value<quesail::CatalogNode>().kind == "querySnippets";
        if (!exists) {
            quesail::CatalogNode node;
            node.kind="querySnippets";node.name="查询库";
            node.database=database->data(0,CatalogRole).value<quesail::CatalogNode>().database;
            roots << addCatalogItem(database,database->data(0,ProfileRole).toString(),node);
        }
    }
    for (auto *root : roots) { qDeleteAll(root->takeChildren()); renderSnippetChildren(root); }
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        const auto node = (*it)->data(0,CatalogRole).value<quesail::CatalogNode>();
        if (node.kind == "snippetGroup" && expanded.contains(node.key)) (*it)->setExpanded(true);
        if (!selected.isEmpty() && node.key == selected) tree_->setCurrentItem(*it);
    }
    updateTreePresentation();
}

int NavigationPane::treeItemCount() const {
    int count = 0;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it)
        ++count;
    return count;
}

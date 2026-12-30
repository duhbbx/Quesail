// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_library_view.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/i18n.hpp"
#include "query_snippet_controller.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonValue>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <stdexcept>
#include <QThreadPool>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::desktop {
namespace {
using quesail::DatabaseKind;
using Icon = quesail::ui::QuickActionIcon;

struct EntryRow {
    QueryLibrary::Selection entry;
    QString name;
    QString groupId;
    QString groupPath;
    QString detail;
    QString modified;
    QString connName;
    QString connLabel;
    DatabaseKind driver = DatabaseKind::PostgreSQL;
    bool bound = true;
};

void stampEntryData(QStandardItem *item, const QueryLibrary::Selection &entry, const QString &groupId) {
    item->setData(entry.key, kQueryLibRoleKey);
    item->setData(static_cast<int>(entry.kind), kQueryLibRoleKind);
    item->setData(groupId, kQueryLibRoleGroup);
    item->setData(entry.profileId, kQueryLibRoleProfileId);
    item->setData(entry.database, kQueryLibRoleDatabase);
    item->setData(entry.schema, kQueryLibRoleSchema);
    item->setData(entry.absPath, kQueryLibRoleAbsPath);
    item->setData(entry.entryId, kQueryLibRoleEntryId);
}

QString scopeDisplayName(const QString &database, const QString &schema) {
    if (!database.isEmpty() && !schema.isEmpty() && schema != database)
        return database + QStringLiteral(" / ") + schema;
    if (!database.isEmpty())
        return database;
    return schema;
}

QString scopeMapKey(const QString &pid, const QString &db, const QString &schema) {
    return pid + QChar(0x1f) + db + QChar(0x1f) + schema;
}

QModelIndex findTreeMatch(const QAbstractItemModel *model, const QModelIndex &parent,
                          const QueryLibrary::Selection &preferred) {
    if (!model || preferred.key.isEmpty())
        return {};
    const int rows = model->rowCount(parent);
    for (int r = 0; r < rows; ++r) {
        const QModelIndex idx = model->index(r, 0, parent);
        const QString key = idx.data(kQueryLibRoleKey).toString();
        if (!key.isEmpty()) {
            const auto kind = static_cast<QueryLibrary::EntryKind>(idx.data(kQueryLibRoleKind).toInt());
            const QString pid = idx.data(kQueryLibRoleProfileId).toString();
            if (key == preferred.key && kind == preferred.kind &&
                (preferred.profileId.isEmpty() || pid == preferred.profileId)) {
                return idx;
            }
        } else if (model->rowCount(idx) > 0) {
            const QModelIndex child = findTreeMatch(model, idx, preferred);
            if (child.isValid())
                return child;
        }
    }
    return {};
}

QModelIndex findFirstTreeLeaf(const QAbstractItemModel *model, const QModelIndex &parent) {
    if (!model)
        return {};
    const int rows = model->rowCount(parent);
    for (int r = 0; r < rows; ++r) {
        const QModelIndex idx = model->index(r, 0, parent);
        if (!idx.data(kQueryLibRoleKey).toString().isEmpty())
            return idx;
        if (model->rowCount(idx) > 0) {
            const QModelIndex leaf = findFirstTreeLeaf(model, idx);
            if (leaf.isValid())
                return leaf;
        }
    }
    return {};
}

void sampleColumnContentRecursive(const QFontMetrics &fm, const QAbstractItemModel *model,
                                  const QModelIndex &parent, int column, int iconExtra,
                                  int &maxWidth, int &remaining) {
    if (remaining <= 0)
        return;
    const int rows = model->rowCount(parent);
    for (int r = 0; r < rows && remaining > 0; ++r) {
        --remaining;
        const QModelIndex idx = model->index(r, column, parent);
        const QString text = idx.data(Qt::DisplayRole).toString();
        if (!text.isEmpty()) {
            const int cellW = fm.horizontalAdvance(text) + iconExtra + 26;
            if (cellW > maxWidth)
                maxWidth = cellW;
        }
        const QModelIndex col0 = model->index(r, 0, parent);
        if (model->rowCount(col0) > 0)
            sampleColumnContentRecursive(fm, model, col0, column, iconExtra, maxWidth, remaining);
    }
}

int measureColumnContent(const QAbstractItemView *view, const QAbstractItemModel *model,
                         int column, const QString &headerText, bool hasIcon, int maxSampleRows) {
    if (!view || !model)
        return 80;
    const QFontMetrics fm(view->fontMetrics());
    QFont headerFont = view->font();
    headerFont.setBold(true);
    int w = QFontMetrics(headerFont).horizontalAdvance(headerText) + 30;
    int remaining = maxSampleRows;
    sampleColumnContentRecursive(fm, model, QModelIndex(), column, hasIcon ? 24 : 0, w, remaining);
    return w;
}

} // namespace

QString queryFileName(QString name) {
    name = name.trimmed();
    if (name.endsWith(QStringLiteral(".sql"), Qt::CaseInsensitive))
        name.chop(4);
    if (name.isEmpty() || name.startsWith(QLatin1Char('.')) || name.size() > 140 ||
        name.contains(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]"))))
        return {};
    return name + QStringLiteral(".sql");
}

QString askQueryName(QWidget *parent, const QString &initial) {
    bool accepted = false;
    const auto name = QInputDialog::getText(parent, quesail::trText(QStringLiteral("查询名称")),
                                            quesail::trText(QStringLiteral("名称")),
                                            QLineEdit::Normal, initial, &accepted);
    if (!accepted || name.trimmed().isEmpty())
        return {};
    const auto file = queryFileName(name);
    if (file.isEmpty()) {
        quesail::ui::MessageDialog::warning(
            parent, quesail::trText(QStringLiteral("查询名称无效")),
            quesail::trText(QStringLiteral("请输入不包含路径或保留字符的名称。")));
    }
    return file;
}

QueryLibrary::QueryLibrary(const QString &id, const QString &db, const QString &schemaName, QDir directory,
                           QuerySnippetController &controller, bool canUseSnippets, bool scanAllScopes,
                           ScopeCollector scopeCollector, ProfileNameResolver profileName,
                           ProfileDriverResolver profileDriver)
    : schema(schemaName),
      folder(std::move(directory)),
      controller(controller),
      canUseSnippets(canUseSnippets),
      scanAllScopesForConnection(scanAllScopes),
      scopeCollector_(std::move(scopeCollector)),
      profileName_(std::move(profileName)),
      profileDriver_(std::move(profileDriver)) {
    profileId = id;
    database = db;
    setObjectName(QStringLiteral("queryLibrary"));
}

QJsonObject QueryLibrary::sessionState() const {
    return {{QStringLiteral("kind"), QStringLiteral("queryLibrary")},
            {QStringLiteral("profileId"), profileId},
            {QStringLiteral("database"), database},
            {QStringLiteral("schema"), schema},
            {QStringLiteral("viewMode"), viewMode == ViewMode::Tree ? QStringLiteral("tree") : QStringLiteral("list")},
            {QStringLiteral("group"), groups && groups->currentIndex() > 0
                                          ? QJsonValue(groups->currentData().toString())
                                          : QJsonValue{}}};
}

bool QueryLibrary::scoped(const quesail::QueryFileGroup &file) const {
    return file.profileId == profileId && file.database == database && file.schema == schema;
}

bool QueryLibrary::scopedTo(const quesail::QueryFileGroup &file, const QueryScopeKey &scope) {
    return file.profileId == scope.profileId && file.database == scope.database && file.schema == scope.schema;
}

void QueryLibrary::populateGroups(quesail::ui::ContextSelect &picker, bool filterMode) const {
    if (filterMode)
        picker.addItem(quesail::trText(QStringLiteral("全部分组")));
    picker.addItem(quesail::trText(QStringLiteral("未分组")), QString{});
    const auto &library = controller.library();
    const auto icon = quesail::ui::quickActionIcon(Icon::Folder, false);
    for (const auto &group : library.groups) {
        if (isAllConnections() ||
            (group.profileId == profileId && (scanAllScopesForConnection || group.database == database))) {
            picker.addTreeItem(icon, group.name, library.groupPath(group.id), group.id, group.parentId);
        }
    }
}

void QueryLibrary::assignFileGroup(const QString &name, const QString &group,
                                   quesail::QuerySnippetLibrary &library,
                                   const QueryScopeKey &scope) const {
    library.files.erase(std::remove_if(library.files.begin(), library.files.end(),
                                       [&](const auto &entry) {
                                           return scopedTo(entry, scope) && entry.fileName == name;
                                       }),
                        library.files.end());
    if (!group.isEmpty())
        library.files.push_back({scope.profileId, scope.database, scope.schema, name, group});
}

void QueryLibrary::assignFileGroup(const QString &name, const QString &group,
                                   quesail::QuerySnippetLibrary &library) const {
    assignFileGroup(name, group, library, {profileId, database, schema});
}

void QueryLibrary::refreshGroups() {
    if (!groups)
        return;
    const auto current = groups->currentData();
    const QSignalBlocker blocker(groups);
    groups->clear();
    populateGroups(*groups, true);
    groups->setCurrentIndex(qMax(0, groups->findData(current)));
}

QString QueryLibrary::connectionName(const QString &pid) const {
    if (pid.isEmpty())
        return quesail::trText(QStringLiteral("未绑定"));
    const QString name = profileName_ ? profileName_(pid) : pid;
    return name.isEmpty() ? quesail::trText(QStringLiteral("未绑定")) : name;
}

QString QueryLibrary::connectionDisplayLabel(const QueryScopeKey &scope) const {
    if (scope.profileId.isEmpty())
        return quesail::trText(QStringLiteral("未绑定"));
    const QString resolvedName = profileName_ ? profileName_(scope.profileId) : scope.profileId;
    QStringList parts{resolvedName.isEmpty() ? quesail::trText(QStringLiteral("未绑定")) : resolvedName};
    if (!scope.database.isEmpty())
        parts << scope.database;
    if (!scope.schema.isEmpty() && scope.schema != scope.database)
        parts << scope.schema;
    return parts.join(QStringLiteral(" / "));
}

DatabaseKind QueryLibrary::driverForProfile(const QString &pid) const {
    return profileDriver_ ? profileDriver_(pid) : DatabaseKind::PostgreSQL;
}

void QueryLibrary::installViewportHooks() {
    if (grid && grid->viewport())
        grid->viewport()->installEventFilter(this);
    if (tree && tree->viewport())
        tree->viewport()->installEventFilter(this);
}

void QueryLibrary::setViewMode(ViewMode mode) {
    if (viewMode == mode && viewStack && viewStack->currentIndex() == (mode == ViewMode::Tree ? 1 : 0))
        return;
    const Selection prev = selection();
    viewMode = mode;
    if (viewStack)
        viewStack->setCurrentIndex(mode == ViewMode::Tree ? 1 : 0);
    if (mode == ViewMode::Tree) {
        if (!selectInTree(prev)) {
            const QModelIndex first = findFirstTreeLeaf(treeModel, {});
            if (first.isValid() && tree)
                tree->setCurrentIndex(first);
        }
    } else if (model && model->rowCount() > 0 && grid) {
        int selected = 0;
        if (!prev.key.isEmpty()) {
            for (int r = 0; r < model->rowCount(); ++r) {
                const QModelIndex idx = model->index(r, 0);
                if (idx.data(kQueryLibRoleKey).toString() == prev.key &&
                    static_cast<EntryKind>(idx.data(kQueryLibRoleKind).toInt()) == prev.kind &&
                    (prev.profileId.isEmpty() || idx.data(kQueryLibRoleProfileId).toString() == prev.profileId)) {
                    selected = r;
                    break;
                }
            }
        }
        grid->selectRow(selected);
        grid->scrollTo(model->index(selected, 0));
    }
    fitColumns();
}

bool QueryLibrary::selectInTree(const Selection &preferred) {
    if (!tree || !treeModel)
        return false;
    const QModelIndex match = findTreeMatch(treeModel, {}, preferred);
    if (!match.isValid())
        return false;
    tree->setCurrentIndex(match);
    tree->scrollTo(match);
    return true;
}

void QueryLibrary::refresh(Selection preferred) {
    const auto &library = controller.library();
    const auto text = filter->text().trimmed();
    const auto type = static_cast<EntryKind>(types->currentData().toInt());
    QSet<QString> visibleGroups;
    if (groups->currentIndex() > 0) {
        const auto selected = groups->currentData().toString();
        visibleGroups.insert(selected);
        if (!selected.isEmpty()) {
            for (int depth = 1; depth < 3; ++depth) {
                for (const auto &group : library.groups) {
                    if (visibleGroups.contains(group.parentId))
                        visibleGroups.insert(group.id);
                }
            }
        }
    }
    const auto matchesGroup = [&](const QString &group) {
        return visibleGroups.isEmpty() || visibleGroups.contains(group);
    };

    QVector<QueryScopeKey> scopesToScan;
    if (scopeCollector_) {
        scopesToScan = scopeCollector_(QString());
    } else if (!isAllConnections()) {
        scopesToScan.append({profileId, database, schema});
    }

    QVector<quesail::QueryLibraryScope> knownCoreScopes;
    knownCoreScopes.reserve(int(scopesToScan.size()) + 1);
    for (const auto &sc : scopesToScan)
        knownCoreScopes.append({sc.profileId, sc.database, sc.schema});
    if (!isAllConnections())
        knownCoreScopes.append({profileId, database, schema});

    QVector<EntryRow> entries;
    if (type != EntryKind::Snippet) {
        const auto index = quesail::syncQueryLibraryIndex(workspaceDir, storePath, knownCoreScopes, library.files);
        QHash<QString, QString> legacyGroups;
        for (const auto &file : library.files) {
            const QString k = scopeMapKey(file.profileId, file.database, file.schema) + QChar(0x1f) + file.fileName;
            legacyGroups.insert(k, file.groupId);
        }
        for (const auto &indexed : index.entries) {
            const bool scopeMatch = isAllConnections()
                                        ? true
                                        : (indexed.profileId == profileId &&
                                           (scanAllScopesForConnection ||
                                            (indexed.database == database && indexed.schema == schema)));
            if (!scopeMatch)
                continue;
            const QString absPath = quesail::resolveQueryLibraryFilePath(workspaceDir, indexed.relativePath);
            const QFileInfo fi(absPath);
            if (absPath.isEmpty() || !fi.isFile() || fi.isSymLink())
                continue;
            const QString diskFileName = fi.fileName();
            const QString legacyGKey = scopeMapKey(indexed.profileId, indexed.database, indexed.schema) +
                                       QChar(0x1f) + diskFileName;
            const QString group = !indexed.groupId.isEmpty() ? indexed.groupId : legacyGroups.value(legacyGKey);
            if (!matchesGroup(group))
                continue;
            const bool isBound = !indexed.profileId.isEmpty() &&
                                 (!profileName_ || !profileName_(indexed.profileId).isEmpty());
            const QueryScopeKey scope{indexed.profileId, indexed.database, indexed.schema};
            const QString connName = isBound ? connectionName(indexed.profileId)
                                             : quesail::trText(QStringLiteral("未绑定"));
            const QString connLabel = isBound ? connectionDisplayLabel(scope)
                                              : (indexed.database.isEmpty()
                                                     ? quesail::trText(QStringLiteral("未绑定"))
                                                     : quesail::trText(QStringLiteral("未绑定 · %1")).arg(
                                                           scopeDisplayName(indexed.database, indexed.schema)));
            if (!(text.isEmpty() || indexed.name.contains(text, Qt::CaseInsensitive) ||
                  diskFileName.contains(text, Qt::CaseInsensitive) ||
                  connLabel.contains(text, Qt::CaseInsensitive))) {
                continue;
            }
            EntryRow row;
            row.entry = {diskFileName, EntryKind::File, indexed.profileId, indexed.database,
                         indexed.schema, absPath, indexed.id};
            row.name = indexed.name;
            row.groupId = group;
            row.groupPath = group.isEmpty() ? quesail::trText(QStringLiteral("未分组"))
                                            : library.groupPath(group);
            row.detail = absPath;
            row.modified = fi.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            row.connName = connName;
            row.connLabel = connLabel;
            row.driver = driverForProfile(indexed.profileId);
            row.bound = isBound;
            entries.push_back(std::move(row));
        }
        std::sort(entries.begin(), entries.end(), [](const EntryRow &a, const EntryRow &b) {
            return QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
        });
    }
    if (type != EntryKind::File && canUseSnippets) {
        for (const auto &snippet : library.snippets) {
            if (snippet.archived)
                continue;
            const bool scopeMatches = isAllConnections()
                                          ? true
                                          : (snippet.profileId == profileId &&
                                             (scanAllScopesForConnection || snippet.database == database));
            if (!scopeMatches || !matchesGroup(snippet.groupId))
                continue;
            const QueryScopeKey scope{snippet.profileId, snippet.database, QString()};
            const QString connName = connectionName(scope.profileId);
            const QString connLabel = connectionDisplayLabel(scope);
            if (text.isEmpty() || snippet.name.contains(text, Qt::CaseInsensitive) ||
                snippet.description.contains(text, Qt::CaseInsensitive) ||
                connLabel.contains(text, Qt::CaseInsensitive)) {
                EntryRow row;
                row.entry = {snippet.id, EntryKind::Snippet, snippet.profileId, snippet.database,
                             QString(), QString()};
                row.name = snippet.name;
                row.groupId = snippet.groupId;
                row.groupPath = snippet.groupId.isEmpty() ? quesail::trText(QStringLiteral("未分组"))
                                                          : library.groupPath(snippet.groupId);
                row.detail = snippet.description;
                row.connName = connName;
                row.connLabel = connLabel;
                row.driver = driverForProfile(snippet.profileId);
                entries.push_back(std::move(row));
            }
        }
    }

    // 1. Populate List / Table model (6 columns).
    model->removeRows(0, model->rowCount());
    int selectedRow = 0;
    const auto previewIcon = quesail::ui::quickActionIcon(Icon::Views, false);
    const auto queryIcon = quesail::ui::quickActionIcon(Icon::Query, false);
    const auto snippetIcon = quesail::ui::quickActionIcon(Icon::Outline, false);
    const auto folderIcon = quesail::ui::quickActionIcon(Icon::Folder, false);
    const auto unboundIcon = quesail::ui::quickActionIcon(Icon::Link, false);
    const auto dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
    QHash<int, QIcon> driverIconCache;
    auto iconForDriver = [&](DatabaseKind drv) -> QIcon {
        const int key = static_cast<int>(drv);
        auto it = driverIconCache.find(key);
        if (it == driverIconCache.end())
            it = driverIconCache.insert(key, quesail::ui::databaseIcon(drv));
        return it.value();
    };

    for (int i = 0; i < int(entries.size()); ++i) {
        const EntryRow &row = entries.at(i);
        const bool matchById = !preferred.entryId.isEmpty() && row.entry.entryId == preferred.entryId;
        const bool matchByKey = row.entry.key == preferred.key && row.entry.kind == preferred.kind &&
                                (preferred.profileId.isEmpty() || row.entry.profileId == preferred.profileId);
        if (matchById || matchByKey) {
            selectedRow = i;
        }
        const bool isSnippet = row.entry.kind == EntryKind::Snippet;
        auto *item = new QStandardItem(isSnippet ? snippetIcon : queryIcon, row.name);
        stampEntryData(item, row.entry, row.groupId);
        item->setToolTip(Qt::convertFromPlainText(row.detail));

        auto *groupItem = new QStandardItem(row.groupPath);
        groupItem->setToolTip(row.groupPath);

        auto *connItem = new QStandardItem(row.bound ? iconForDriver(row.driver) : unboundIcon, row.connLabel);
        connItem->setToolTip(row.connLabel);

        auto *preview = new QStandardItem(previewIcon, quesail::trText(QStringLiteral("预览")));
        preview->setAccessibleText(quesail::trText(QStringLiteral("预览 %1 的 SQL")).arg(row.name));

        model->appendRow({item,
                          new QStandardItem(quesail::trText(isSnippet ? QStringLiteral("查询片段") : QStringLiteral("SQL 文件"))),
                          groupItem,
                          new QStandardItem(row.modified),
                          connItem,
                          preview});
    }

    if (model->rowCount() > 0 && grid) {
        grid->selectRow(selectedRow);
        if (!preferred.key.isEmpty())
            grid->scrollTo(model->index(selectedRow, 0));
    }

    // 2. Populate Tree model (4 columns: 名称, 类型, 修改时间, SQL).
    if (treeModel) {
        treeModel->removeRows(0, treeModel->rowCount());
        QHash<QString, const quesail::QuerySnippetGroup *> groupById;
        for (const auto &g : library.groups)
            groupById.insert(g.id, &g);

        QSet<QString> distinctScopes;
        for (const auto &row : entries) {
            distinctScopes.insert(scopeMapKey(row.entry.profileId, row.entry.database, row.entry.schema));
        }
        const bool showProfileNodes = isAllConnections();
        const bool showDbNodesForSingleConn = !isAllConnections() && distinctScopes.size() > 1;

        QHash<QString, QStandardItem *> profileNodes;
        QHash<QString, int> profileCounts;
        QHash<QString, QStandardItem *> scopeNodes;
        QHash<QString, int> scopeCounts;
        QHash<QString, QStandardItem *> groupNodes;

        auto makeContainerRow = [](const QIcon &icon, const QString &label,
                                   const QString &pid, const QString &db, const QString &sc,
                                   const QString &groupId) -> QList<QStandardItem *> {
            auto *nameItem = new QStandardItem(icon, label);
            nameItem->setData(QString(), kQueryLibRoleKey);
            nameItem->setData(groupId, kQueryLibRoleGroup);
            nameItem->setData(pid, kQueryLibRoleProfileId);
            nameItem->setData(db, kQueryLibRoleDatabase);
            nameItem->setData(sc, kQueryLibRoleSchema);
            nameItem->setToolTip(label);
            QFont f = nameItem->font();
            f.setBold(true);
            nameItem->setFont(f);
            auto *countItem = new QStandardItem;
            auto *emptyTime = new QStandardItem;
            auto *emptyPreview = new QStandardItem;
            return {nameItem, countItem, emptyTime, emptyPreview};
        };

        for (const auto &row : entries) {
            QStandardItem *parentItem = treeModel->invisibleRootItem();
            if (showProfileNodes) {
                const QString profKey = row.bound ? row.entry.profileId : QString();
                auto it = profileNodes.find(profKey);
                if (it == profileNodes.end()) {
                    const QList<QStandardItem *> nodeRow = makeContainerRow(
                        row.bound ? iconForDriver(row.driver) : unboundIcon,
                        row.bound ? row.connName : quesail::trText(QStringLiteral("未绑定")),
                        profKey, QString(), QString(), QString());
                    parentItem->appendRow(nodeRow);
                    it = profileNodes.insert(profKey, nodeRow.at(0));
                }
                parentItem = it.value();
                profileCounts[profKey] += 1;
            }

            const QString scopeLabel = scopeDisplayName(row.entry.database, row.entry.schema);
            const bool needScopeNode = !scopeLabel.isEmpty() && (showProfileNodes || showDbNodesForSingleConn);
            if (needScopeNode) {
                const QString skey = scopeMapKey(row.entry.profileId, row.entry.database, row.entry.schema);
                auto it = scopeNodes.find(skey);
                if (it == scopeNodes.end()) {
                    const QList<QStandardItem *> nodeRow = makeContainerRow(
                        dbIcon, scopeLabel, row.entry.profileId, row.entry.database, row.entry.schema, QString());
                    parentItem->appendRow(nodeRow);
                    it = scopeNodes.insert(skey, nodeRow.at(0));
                }
                parentItem = it.value();
                scopeCounts[skey] += 1;
            }

            if (!row.groupId.isEmpty() && groupById.contains(row.groupId)) {
                QVector<const quesail::QuerySnippetGroup *> chain;
                QSet<QString> visited;
                QString curId = row.groupId;
                while (!curId.isEmpty() && !visited.contains(curId) && groupById.contains(curId)) {
                    visited.insert(curId);
                    const quesail::QuerySnippetGroup *g = groupById.value(curId);
                    chain.prepend(g);
                    curId = g->parentId;
                }
                const QString baseKey = scopeMapKey(row.entry.profileId, row.entry.database, row.entry.schema);
                for (const quesail::QuerySnippetGroup *g : chain) {
                    const QString gkey = baseKey + QChar(0x1f) + g->id;
                    auto it = groupNodes.find(gkey);
                    if (it == groupNodes.end()) {
                        const QList<QStandardItem *> nodeRow = makeContainerRow(
                            folderIcon, g->name, row.entry.profileId,
                            row.entry.database, row.entry.schema, g->id);
                        parentItem->appendRow(nodeRow);
                        it = groupNodes.insert(gkey, nodeRow.at(0));
                    }
                    parentItem = it.value();
                }
            }

            const bool isSnippet = row.entry.kind == EntryKind::Snippet;
            auto *leaf = new QStandardItem(isSnippet ? snippetIcon : queryIcon, row.name);
            stampEntryData(leaf, row.entry, row.groupId);
            leaf->setToolTip(Qt::convertFromPlainText(row.detail));
            auto *preview = new QStandardItem(previewIcon, quesail::trText(QStringLiteral("预览")));
            preview->setAccessibleText(quesail::trText(QStringLiteral("预览 %1 的 SQL")).arg(row.name));
            parentItem->appendRow({leaf,
                                   new QStandardItem(quesail::trText(isSnippet ? QStringLiteral("查询片段")
                                                                               : QStringLiteral("SQL 文件"))),
                                   new QStandardItem(row.modified),
                                   preview});
        }

        // Fill container counts cleanly in col 1.
        for (auto it = profileNodes.cbegin(); it != profileNodes.cend(); ++it) {
            QStandardItem *parent = it.value()->parent() ? it.value()->parent() : treeModel->invisibleRootItem();
            if (QStandardItem *cnt = parent->child(it.value()->row(), 1))
                cnt->setText(quesail::trText(QStringLiteral("%1 条")).arg(profileCounts.value(it.key())));
        }
        for (auto it = scopeNodes.cbegin(); it != scopeNodes.cend(); ++it) {
            QStandardItem *parent = it.value()->parent() ? it.value()->parent() : treeModel->invisibleRootItem();
            if (QStandardItem *cnt = parent->child(it.value()->row(), 1))
                cnt->setText(quesail::trText(QStringLiteral("%1 条")).arg(scopeCounts.value(it.key())));
        }

        if (tree) {
            if (entries.size() <= 200)
                tree->expandAll();
            else
                tree->expandToDepth(1);
            if (!selectInTree(preferred)) {
                const QModelIndex first = findFirstTreeLeaf(treeModel, {});
                if (first.isValid())
                    tree->setCurrentIndex(first);
            }
        }
    }

    if (hint) {
        hint->setText(model->rowCount() ? quesail::trText(QStringLiteral("%1 条查询")).arg(model->rowCount())
                                        : quesail::trText(QStringLiteral("没有匹配的查询")));
    }
    fitColumns();
}

void QueryLibrary::refresh() { refresh(selection()); }

void QueryLibrary::showFilePath(const QString &name, const QueryScopeKey &scope,
                                const QString &absPath, const QString &entryId) {
    Selection pref{name, EntryKind::File, scope.profileId, scope.database, scope.schema,
                   absPath, entryId};
    refresh(pref);
    const auto cur = selection();
    if (cur.kind == EntryKind::File &&
        ((!entryId.isEmpty() && cur.entryId == entryId) ||
         (cur.key == name && (scope.profileId.isEmpty() || cur.profileId == scope.profileId)))) {
        return;
    }
    const QSignalBlocker typeBlock(types), groupBlock(groups), filterBlock(filter);
    types->setCurrentIndex(0);
    groups->setCurrentIndex(0);
    if (!name.contains(filter->text().trimmed(), Qt::CaseInsensitive))
        filter->clear();
    refresh(pref);
}

void QueryLibrary::showFile(const QString &name, const QueryScopeKey &scope, const QDir &targetFolder) {
    showFilePath(name, scope, targetFolder.filePath(name));
}

void QueryLibrary::showFile(const QString &name) {
    showFile(name, {profileId, database, schema}, folder);
}

void QueryLibrary::fitColumns() {
    if (fittingColumns_)
        return;
    fittingColumns_ = true;
    fitGridColumns();
    fitTreeColumns();
    fittingColumns_ = false;
}

void QueryLibrary::fitGridColumns() {
    if (!grid || !model || model->columnCount() < 6)
        return;
    int avail = grid->viewport()->width();
    if (avail < 300)
        avail = qMax(520, width() - 4);
    if (grid->verticalScrollBar() && grid->verticalScrollBar()->isVisible())
        avail = qMax(300, avail);

    const auto hdr = [this](int c) { return model->headerData(c, Qt::Horizontal).toString(); };
    const int idealName = measureColumnContent(grid, model, 0, hdr(0), true, 60);
    const int idealType = measureColumnContent(grid, model, 1, hdr(1), false, 60);
    const int idealGroup = measureColumnContent(grid, model, 2, hdr(2), false, 60);
    const int idealTime = measureColumnContent(grid, model, 3, hdr(3), false, 60);
    const int idealConn = measureColumnContent(grid, model, 4, hdr(4), true, 60);
    const int idealPreview = measureColumnContent(grid, model, 5, hdr(5), true, 60);

    const int wPreview = qBound(72, idealPreview, 92);
    const int wType = qBound(72, idealType, 104);
    const int wTime = qBound(124, idealTime, 152);

    const int rem = qMax(290, avail - wPreview - wType - wTime);
    const int minName = 120;
    const int minGroup = 70;
    const int minConn = 100;

    int wantName = qMax(140, idealName);
    int wantGroup = qMax(80, qMin(idealGroup, qMax(130, (rem * 22) / 100)));
    int wantConn = qMax(130, qMin(idealConn, qMax(260, (rem * 42) / 100)));

    int wName = wantName;
    int wGroup = wantGroup;
    int wConn = wantConn;
    const int wantTotal = wantName + wantGroup + wantConn;
    if (wantTotal <= rem) {
        const int extra = rem - wantTotal;
        wName += (extra * 55) / 100;
        wConn += (extra * 30) / 100;
        wGroup = rem - wName - wConn;
    } else {
        const int flexTotal = qMax(1, rem - minName - minGroup - minConn);
        const int overName = qMax(0, wantName - minName);
        const int overGroup = qMax(0, wantGroup - minGroup);
        const int overConn = qMax(0, wantConn - minConn);
        const int overSum = qMax(1, overName + overGroup + overConn);
        wName = minName + (flexTotal * overName) / overSum;
        wConn = minConn + (flexTotal * overConn) / overSum;
        wGroup = rem - wName - wConn;
    }

    grid->setColumnWidth(0, qMax(minName, wName));
    grid->setColumnWidth(1, wType);
    grid->setColumnWidth(2, qMax(minGroup, wGroup));
    grid->setColumnWidth(3, wTime);
    grid->setColumnWidth(4, qMax(minConn, wConn));
    grid->setColumnWidth(5, wPreview);
}

void QueryLibrary::fitTreeColumns() {
    if (!tree || !treeModel || treeModel->columnCount() < 4)
        return;
    int avail = tree->viewport()->width();
    if (avail < 300)
        avail = qMax(520, width() - 4);

    const auto hdr = [this](int c) { return treeModel->headerData(c, Qt::Horizontal).toString(); };
    const int idealType = measureColumnContent(tree, treeModel, 1, hdr(1), false, 60);
    const int idealTime = measureColumnContent(tree, treeModel, 2, hdr(2), false, 60);
    const int idealPreview = measureColumnContent(tree, treeModel, 3, hdr(3), true, 60);

    const int wPreview = qBound(78, idealPreview, 96);
    const int wTime = qBound(138, idealTime, 168);
    const int wType = qBound(84, idealType, 120);
    const int wName = qMax(200, avail - wPreview - wTime - wType);

    tree->setColumnWidth(0, wName);
    tree->setColumnWidth(1, wType);
    tree->setColumnWidth(2, wTime);
    tree->setColumnWidth(3, wPreview);
}

bool QueryLibrary::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::Resize &&
        ((grid && watched == grid->viewport()) || (tree && watched == tree->viewport()))) {
        fitColumns();
    }
    return WorkspacePane::eventFilter(watched, event);
}

void QueryLibrary::resizeEvent(QResizeEvent *event) {
    WorkspacePane::resizeEvent(event);
    fitColumns();
}

QModelIndex QueryLibrary::selectedIndex() const {
    if (viewMode == ViewMode::Tree && tree)
        return tree->currentIndex().siblingAtColumn(0);
    return grid ? grid->currentIndex().siblingAtColumn(0) : QModelIndex{};
}

QueryLibrary::Selection QueryLibrary::selection() const {
    return entryAt(selectedIndex());
}

QueryLibrary::Selection QueryLibrary::entryAt(const QModelIndex &index) const {
    if (!index.isValid())
        return {};
    const auto item = index.siblingAtColumn(0);
    return {item.data(kQueryLibRoleKey).toString(),
            static_cast<EntryKind>(item.data(kQueryLibRoleKind).toInt()),
            item.data(kQueryLibRoleProfileId).toString(),
            item.data(kQueryLibRoleDatabase).toString(),
            item.data(kQueryLibRoleSchema).toString(),
            item.data(kQueryLibRoleAbsPath).toString(),
            item.data(kQueryLibRoleEntryId).toString()};
}

QuerySqlPreview::QuerySqlPreview(QueryLibrary &library)
    : QFrame(&library), library_(library) {
    setObjectName(QStringLiteral("querySqlPreview"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 10);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout;
    title_ = new QLabel(this);
    title_->setObjectName(QStringLiteral("querySqlPreviewTitle"));
    title_->setTextFormat(Qt::PlainText);
    title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    header->addWidget(title_, 1);
    copy_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 SQL")),
                                    QStringLiteral("copyQueryPreview"), Icon::Copy, this);
    copy_->setFocusPolicy(Qt::StrongFocus);
    header->addWidget(copy_);
    layout->addLayout(header);
    editor_ = new SqlReadOnlyView(this);
    editor_->setObjectName(QStringLiteral("querySqlPreviewEditor"));
    editor_->setAccessibleName(quesail::trText(QStringLiteral("SQL 预览")));
    editor_->setDatabaseKind(DatabaseKind::PostgreSQL);
    editor_->setFormattingEnabled(false);
    editor_->setContextMenuPolicy(Qt::NoContextMenu);
    layout->addWidget(editor_, 1);
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("muted"));
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();

    openDelay_.setSingleShot(true);
    openDelay_.setInterval(280);
    closeDelay_.setSingleShot(true);
    closeDelay_.setInterval(260);
    connect(&openDelay_, &QTimer::timeout, this, [this] {
        if (activeView_)
            present(activeView_, pending_);
    });
    connect(&closeDelay_, &QTimer::timeout, this, [this] {
        if (!underMouse())
            dismiss();
    });
    connect(copy_, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(sql_);
        copy_->setText(quesail::trText(QStringLiteral("已复制")));
    });
    auto *escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, this, [this] {
        dismiss();
        if (library_.viewMode == QueryLibrary::ViewMode::Tree && library_.tree)
            library_.tree->setFocus();
        else if (library_.grid)
            library_.grid->setFocus();
    });

    auto hookView = [this](QAbstractItemView *view, QPointer<QWidget> &vpRef) {
        if (!view)
            return;
        vpRef = view->viewport();
        if (vpRef) {
            vpRef->setMouseTracking(true);
            vpRef->installEventFilter(this);
        }
        view->installEventFilter(this);
        connect(view, &QAbstractItemView::clicked, this, [this, view](const QModelIndex &index) {
            present(view, index);
        });
        connect(view, &QAbstractItemView::activated, this, [this, view](const QModelIndex &index) {
            if (!isTrigger(view, index))
                return;
            present(view, index);
            if (isVisible())
                editor_->setFocus(Qt::OtherFocusReason);
        });
        if (auto *vs = view->verticalScrollBar())
            connect(vs, &QScrollBar::valueChanged, this, [this] { dismiss(); });
        if (auto *hs = view->horizontalScrollBar())
            connect(hs, &QScrollBar::valueChanged, this, [this] { dismiss(); });
        if (auto *m = view->model())
            connect(m, &QAbstractItemModel::rowsAboutToBeRemoved, this, [this] { dismiss(); });
    };

    hookView(library_.grid, gridViewport_);
    hookView(library_.tree, treeViewport_);
    if (library_.viewStack)
        connect(library_.viewStack, &QStackedWidget::currentChanged, this, [this] { dismiss(); });
    library_.installEventFilter(this);
    installEventFilter(this);
    hide();
}

QAbstractItemView *QuerySqlPreview::viewForViewport(QObject *obj) const {
    if (obj && obj == gridViewport_.data())
        return library_.grid;
    if (obj && obj == treeViewport_.data())
        return library_.tree;
    return nullptr;
}

bool QuerySqlPreview::isTrigger(QAbstractItemView *view, const QModelIndex &index) const {
    if (!view || !index.isValid())
        return false;
    const int expectedCol = (view == library_.tree)
                                ? QueryLibrary::treePreviewColumn
                                : QueryLibrary::previewColumn;
    if (index.column() != expectedCol)
        return false;
    return !library_.entryAt(index).key.isEmpty();
}

bool QuerySqlPreview::eventFilter(QObject *watched, QEvent *event) {
    if (QAbstractItemView *view = viewForViewport(watched); view && event->type() == QEvent::MouseMove) {
        const auto index = view->indexAt(static_cast<QMouseEvent *>(event)->pos());
        if (isTrigger(view, index)) {
            view->viewport()->setCursor(Qt::PointingHandCursor);
            closeDelay_.stop();
            if (activeView_ == view && index == current_) {
                cancelPending();
            } else if (activeView_ != view || index != pending_) {
                activeView_ = view;
                pending_ = index;
                openDelay_.start();
            }
        } else {
            view->viewport()->unsetCursor();
            leaveTrigger();
        }
    } else if (event->type() == QEvent::Leave && (viewForViewport(watched) || watched == this)) {
        if (QAbstractItemView *v = viewForViewport(watched))
            v->viewport()->unsetCursor();
        leaveTrigger();
    } else if (watched == this && event->type() == QEvent::Enter) {
        cancelPending();
        closeDelay_.stop();
    } else if (watched == &library_ && (event->type() == QEvent::Hide || event->type() == QEvent::Resize)) {
        dismiss();
    } else if ((watched == library_.grid || watched == library_.tree) &&
               event->type() == QEvent::KeyPress && isVisible() &&
               static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
        dismiss();
        return true;
    }
    return false;
}

void QuerySqlPreview::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
                      "QFrame#querySqlPreview { background:%1; border:1px solid %2; border-radius:3px; }"
                      "QLabel#querySqlPreviewTitle { font-weight:600; color:%3; }"
                      "QPlainTextEdit#querySqlPreviewEditor { border:1px solid %4; border-radius:4px; }")
                      .arg(c.bgSurface, c.border, c.textPrimary, c.borderSubtle));
}

void QuerySqlPreview::cancelPending() {
    pending_ = QPersistentModelIndex{};
    openDelay_.stop();
}

void QuerySqlPreview::leaveTrigger() {
    cancelPending();
    if (isVisible() && !closeDelay_.isActive())
        closeDelay_.start();
}

void QuerySqlPreview::dismiss() {
    cancelPending();
    closeDelay_.stop();
    current_ = QPersistentModelIndex{};
    activeView_.clear();
    sql_.clear();
    ++request_;
    hide();
}

void QuerySqlPreview::present(QAbstractItemView *view, const QModelIndex &index) {
    if (!isTrigger(view, index) || !library_.isVisible())
        return;
    cancelPending();
    closeDelay_.stop();
    if (isVisible() && activeView_ == view && current_ == index)
        return;

    const auto cell = view->visualRect(index).intersected(view->viewport()->rect());
    if (cell.isEmpty())
        return;
    const QRect anchor(view->viewport()->mapTo(&library_, cell.topLeft()), cell.size());
    const auto area = library_.rect().adjusted(8, 8, -8, -8);
    const int below = area.bottom() - anchor.bottom();
    const int above = anchor.top() - area.top();
    const bool useBelow = below >= 296 || below >= above;
    const int w = qMin(560, area.width());
    const int h = qMin(296, (useBelow ? below : above) - 4);
    if (w < 180 || h < 104)
        return;
    setGeometry(qBound(area.left(), anchor.right() - w + 1, area.right() - w + 1),
                useBelow ? anchor.bottom() + 4 : anchor.top() - h - 4, w, h);

    const auto name = index.siblingAtColumn(0).data().toString();
    title_->setText(title_->fontMetrics().elidedText(name, Qt::ElideRight, w - 132));
    title_->setToolTip(name);
    activeView_ = view;
    current_ = index;
    sql_.clear();
    copy_->setText(quesail::trText(QStringLiteral("复制 SQL")));
    copy_->setEnabled(false);

    const auto entry = library_.entryAt(index);
    editor_->setDatabaseKind(library_.driverForProfile(entry.profileId));
    editor_->setSourceSql({});
    status_->setText(quesail::trText(QStringLiteral("正在读取 SQL…")));
    status_->show();
    raise();
    show();

    const auto request = ++request_;
    if (entry.kind == QueryLibrary::EntryKind::Snippet) {
        const auto &snippets = library_.controller.library().snippets;
        const auto snippet = std::find_if(snippets.cbegin(), snippets.cend(),
                                          [&](const auto &candidate) { return candidate.id == entry.key; });
        if (snippet != snippets.cend())
            showSql(snippet->sql);
        else
            showSql({}, quesail::trText(QStringLiteral("查询片段已不可用")));
        return;
    }

    const QString path = !entry.absPath.isEmpty() ? entry.absPath : library_.folder.filePath(entry.key);
    QThreadPool::globalInstance()->start([guard = QPointer<QuerySqlPreview>(this), request, path] {
        QString sql, notice;
        bool copyable = true;
        try {
            const QFileInfo file(path);
            if (!file.isFile() || file.isSymLink())
                throw std::runtime_error("查询文件已不可用");
            if (file.size() > quesail::defaultScriptBytes) {
                sql = quesail::readScriptPrefix(path);
                notice = quesail::trText(QStringLiteral("文件超过 4 MiB，仅预览开头。打开 SQL 文件可查看全文。"));
                copyable = false;
            } else {
                sql = quesail::readScriptDocument(path).text;
            }
        } catch (const std::exception &error) {
            notice = QString::fromUtf8(error.what());
        }
        QMetaObject::invokeMethod(qApp, [guard, request, sql, notice, copyable] {
            if (guard && guard->request_ == request)
                guard->showSql(sql, notice, copyable);
        }, Qt::QueuedConnection);
    });
}

void QuerySqlPreview::showSql(const QString &sql, QString notice, bool copyable) {
    constexpr int previewLimit = 16000;
    auto visibleSql = sql.left(previewLimit);
    if (sql.size() > previewLimit) {
        if (visibleSql.at(visibleSql.size() - 1).isHighSurrogate())
            visibleSql.chop(1);
        if (notice.isEmpty())
            notice = quesail::trText(QStringLiteral("仅显示 SQL 开头，复制可获取全文。"));
    }
    if (sql.isEmpty() && notice.isEmpty())
        notice = quesail::trText(QStringLiteral("此查询没有 SQL 内容。"));
    sql_ = copyable ? sql : QString{};
    copy_->setEnabled(!sql_.isEmpty());
    editor_->setSourceSql(visibleSql);
    status_->setText(notice);
    status_->setVisible(!notice.isEmpty());
}

QString selectedQueryGroup(QWidget &parent, const QueryLibrary &library) {
    quesail::ui::Dialog dialog(&parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("移动到查询分组")));
    auto *layout = new QVBoxLayout(&dialog);
    auto *picker = new quesail::ui::ContextSelect(&dialog, quesail::ui::ContextSelect::View::Tree);
    picker->setObjectName(QStringLiteral("moveQueryGroup"));
    picker->setSearchPlaceholder(quesail::trText(QStringLiteral("搜索分组…")));
    library.populateGroups(*picker, false);
    picker->setCurrentIndex(qMax(0, picker->findData(library.selectedIndex().data(kQueryLibRoleGroup))));
    layout->addWidget(picker);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("移动")));
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return {};
    const auto group = picker->currentData().toString();
    return group.isEmpty() ? QStringLiteral("") : group;
}

void createLibraryQuery(QueryLibrary &library, const ApplicationSettings &settings,
                        const quesail::ConnectionProfile *profile,
                        const QueryScopeKey &targetScope, const QDir &targetFolder,
                        quesail::MetadataSnapshotPtr metadata, const QString &storePath) {
    quesail::ui::Dialog dialog(&library);
    dialog.setObjectName(QStringLiteral("newLibraryQueryDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建查询语句")));
    dialog.resize(720, 470);
    auto *layout = new QVBoxLayout(&dialog);
    auto *fields = new QFormLayout;
    auto *name = new quesail::ui::TextInput;
    name->setObjectName(QStringLiteral("newLibraryQueryName"));
    fields->addRow(quesail::trText(QStringLiteral("名称")), name);
    layout->addLayout(fields);

    auto *editor = new SqlEditor(&dialog);
    editor->setObjectName(QStringLiteral("newLibraryQuerySql"));
    editor->setAccessibleName(quesail::trText(QStringLiteral("SQL 语句")));
    editor->setPlaceholderText(quesail::trText(QStringLiteral("输入 SQL…")));
    if (profile)
        editor->setDatabaseContext(*profile, targetScope.database, targetScope.schema);
    editor->setMetadataSnapshot(std::move(metadata));
    editor->setQuerySafetyPolicy(settings.querySafety);
    editor->applyPreferences(settings);
    layout->addWidget(editor, 1);

    auto *error = new QLabel;
    error->setObjectName(QStringLiteral("newLibraryQueryError"));
    error->setTextFormat(Qt::PlainText);
    error->setWordWrap(true);
    error->hide();
    layout->addWidget(error);
    auto *buttons = new quesail::ui::FormButtons(&dialog);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setEnabled(false);
    layout->addWidget(buttons);
    const auto edited = [=] {
        error->hide();
        save->setEnabled(!name->text().trimmed().isEmpty() && !editor->document()->isEmpty());
    };
    QObject::connect(name, &QLineEdit::textChanged, &dialog, edited);
    QObject::connect(editor, &QPlainTextEdit::textChanged, &dialog, edited);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QString savedName;
    QString savedAbsPath;
    QString savedEntryId;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto filename = queryFileName(name->text());
        try {
            if (filename.isEmpty())
                throw std::runtime_error("请输入不含路径或保留字符的名称（最多 140 个字符）。");
            if (editor->document()->characterCount() - 1 > quesail::defaultScriptBytes)
                throw std::runtime_error("SQL 文本超过 4 MiB");
            const auto sql = editor->toPlainText();
            if (sql.trimmed().isEmpty())
                throw std::runtime_error("请输入 SQL 语句。");

            const auto existingIdx = quesail::loadQueryLibraryIndex(storePath);
            if (existingIdx.findByScopeAndName(targetScope.profileId, targetScope.database,
                                               targetScope.schema, filename)) {
                throw std::runtime_error("查询库中已有同名文件");
            }

            const QString workspace = library.workspaceDir;
            const QString relPath = quesail::allocateQueryLibraryFilePath(workspace, filename);
            const QString target = quesail::resolveQueryLibraryFilePath(workspace, relPath);
            const QDir filesDir(quesail::queryLibraryFilesDirectory(workspace));
            if (!filesDir.mkpath(QStringLiteral(".")))
                throw std::runtime_error("无法创建查询库目录");
            QTemporaryDir staging(filesDir.filePath(QStringLiteral(".new-query-XXXXXX")));
            if (!staging.isValid())
                throw std::runtime_error(staging.errorString().toStdString());
            QFile file(staging.filePath(QStringLiteral("statement.sql")));
            quesail::writeScriptDocument({}, file.fileName(), sql);
            if (!file.rename(target)) {
                const QFileInfo info(target);
                if (info.exists() || info.isSymLink())
                    throw std::runtime_error("查询库中已有同名文件");
                throw std::runtime_error(file.errorString().toStdString());
            }
            const auto group = library.groups->currentData().toString();
            bool assignGroup = !group.isEmpty();
            if (assignGroup && library.isAllConnections()) {
                const auto &groups = library.controller.library().groups;
                const auto it = std::find_if(groups.cbegin(), groups.cend(), [&](const auto &g) {
                    return g.id == group && g.profileId == targetScope.profileId;
                });
                assignGroup = (it != groups.cend());
            }
            const QString effectiveGroup = assignGroup ? group : QString();
            const QString diskFileName = QFileInfo(target).fileName();
            const auto entry = quesail::registerQueryLibraryFile(
                workspace, storePath, QFileInfo(filename).completeBaseName(), relPath,
                {targetScope.profileId, targetScope.database, targetScope.schema}, effectiveGroup);
            if (assignGroup) {
                try {
                    quesail::updateQuerySnippets(storePath, [&](auto &data) {
                        library.assignFileGroup(diskFileName, effectiveGroup, data, targetScope);
                    });
                } catch (...) {
                    if (!file.rename(staging.filePath(QStringLiteral("statement.sql"))))
                        throw std::runtime_error("分组未保存，SQL 文件已保存在查询库的未分组列表中。");
                    throw;
                }
            }
            savedName = diskFileName;
            savedAbsPath = target;
            savedEntryId = entry.id;
            dialog.accept();
        } catch (const std::exception &e) {
            error->setText(QString::fromUtf8(e.what()));
            error->show();
        }
    });
    name->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return;
    try {
        library.controller.reload();
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(&library, quesail::trText(QStringLiteral("刷新查询库失败")),
                                            QString::fromUtf8(e.what()));
    }
    library.showFilePath(savedName, targetScope, savedAbsPath, savedEntryId);
}

} // namespace quesail::desktop

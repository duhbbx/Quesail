// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "script_repo_query_tree.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetrics>
#include <QInputDialog>
#include <QLineEdit>
#include <QList>
#include <QPainter>
#include <QSignalBlocker>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <sqlite3.h>

namespace quesail::desktop {
namespace {

using namespace script_repo_roles;

QString normalizeRel(const QString &raw) {
    QString clean = QDir::fromNativeSeparators(raw.trimmed());
    while (clean.startsWith(QStringLiteral("./")))
        clean = clean.mid(2);
    return clean;
}

QString scopeKey(const QString &pid, const QString &db, const QString &sc) {
    return pid + QChar(0x1f) + db + QChar(0x1f) + sc;
}

QString scopeLabelFor(const QString &db, const QString &sc) {
    if (db.isEmpty())
        return sc;
    if (sc.isEmpty() || sc == db)
        return db;
    return db + QStringLiteral(" / ") + sc;
}

QString sanitizeKeySegment(const QString &raw) {
    QString out = raw;
    out.replace(QLatin1Char('/'), QLatin1Char('_'));
    out.replace(QChar(0x1f), QLatin1Char('_'));
    return out;
}

QVector<quesail::QueryLibraryScope> collectKnownScopes(
    const QString &storePath,
    const QueryLibraryMetadataInput &input) {
    QVector<quesail::QueryLibraryScope> result;
    QSet<QString> seen;
    auto addScope = [&](const QString &pid, const QString &db, const QString &sc) {
        if (pid.isEmpty())
            return;
        const auto it = std::find_if(input.profiles.cbegin(), input.profiles.cend(),
                                     [&](const auto &p) { return p.id == pid; });
        const bool isSqlite = (it != input.profiles.cend() && it->driver == quesail::DatabaseKind::SQLite);
        const QString effDb = isSqlite ? QString() : db;
        const QString effSc = isSqlite ? QString() : sc;
        const QString key = scopeKey(pid, effDb, effSc);
        if (seen.contains(key))
            return;
        seen.insert(key);
        result.append(quesail::QueryLibraryScope{pid, effDb, effSc});
    };

    for (const auto &p : input.profiles) {
        if (quesail::isNonDatabaseConnection(p.driver))
            continue;
        addScope(p.id, QString(), QString());
        if (!p.database.isEmpty())
            addScope(p.id, p.database, QString());
    }
    for (const auto &f : input.snippetLibrary.files)
        addScope(f.profileId, f.database, f.schema);
    for (const auto &s : input.snippetLibrary.snippets)
        addScope(s.profileId, s.database, QString());
    for (const auto &g : input.snippetLibrary.groups)
        addScope(g.profileId, g.database, QString());
    for (const auto &ms : input.cachedMetadataScopes)
        addScope(ms.profileId, ms.database, ms.schema);
    if (!storePath.trimmed().isEmpty() && QFileInfo::exists(storePath)) {
        sqlite3 *db = nullptr;
        if (sqlite3_open_v2(storePath.toUtf8().constData(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK && db) {
            sqlite3_stmt *stmt = nullptr;
            const char *sql = "SELECT DISTINCT profile_id, database_name, schema_name FROM scopes WHERE invalidated=0";
            if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
                while (sqlite3_step(stmt) == SQLITE_ROW) {
                    const auto col = [stmt](int i) {
                        const unsigned char *raw = sqlite3_column_text(stmt, i);
                        return raw ? QString::fromUtf8(reinterpret_cast<const char *>(raw)) : QString();
                    };
                    addScope(col(0), col(1), col(2));
                }
                sqlite3_finalize(stmt);
            }
            sqlite3_close(db);
        }
    }
    return result;
}

QString canonicalOrCleanPath(const QString &path) {
    if (path.trimmed().isEmpty())
        return {};
    const QFileInfo fi(path.trimmed());
    const QString canon = fi.canonicalFilePath();
    return QDir::cleanPath(canon.isEmpty() ? fi.absoluteFilePath() : canon);
}

QColor tintForStatus(const QString &statusCode, const QColor &warningColor,
                     const QColor &dangerColor, const QColor &successColor) {
    if (statusCode.contains(QLatin1Char('D')))
        return dangerColor;
    if (statusCode == QLatin1String("??") || statusCode.contains(QLatin1Char('A')))
        return successColor;
    return warningColor;
}

} // namespace

bool isQueryLibraryRepoPath(const QString &dataDirectory, const QString &repoRoot) {
    if (dataDirectory.trimmed().isEmpty() || repoRoot.trimmed().isEmpty())
        return false;
    const QString queryRoot = canonicalOrCleanPath(QDir(dataDirectory).filePath(QStringLiteral("queries")));
    return canonicalOrCleanPath(repoRoot) == queryRoot;
}

QueryLibraryMetadataInput captureQueryLibraryMetadataInput(
    const QVector<quesail::ConnectionProfile> &profiles,
    const quesail::QuerySnippetLibrary &snippetLibrary,
    const MetadataController *metadata) {
    QueryLibraryMetadataInput input;
    input.profiles = profiles;
    input.snippetLibrary = snippetLibrary;
    if (metadata) {
        for (const auto &snap : metadata->cachedSnapshots()) {
            if (snap && !snap->profileId.isEmpty())
                input.cachedMetadataScopes.append(quesail::QueryLibraryScope{snap->profileId, snap->database, snap->schema});
        }
    }
    return input;
}

QHash<QString, QueryLibraryRepoEntryMeta> resolveQueryLibraryRepoMetadataFromInput(
    const QString &dataDirectory,
    const QueryLibraryMetadataInput &input) {
    QHash<QString, QueryLibraryRepoEntryMeta> out;
    if (dataDirectory.trimmed().isEmpty())
        return out;

    const QString storePath = quesail::localStorePath(dataDirectory);
    const auto knownScopes = collectKnownScopes(storePath, input);
    const auto index = quesail::syncQueryLibraryIndex(dataDirectory, storePath, knownScopes, input.snippetLibrary.files);

    QHash<QString, const quesail::ConnectionProfile *> profileById;
    for (const auto &p : input.profiles)
        profileById.insert(p.id, &p);

    QHash<QString, const quesail::QuerySnippetGroup *> groupById;
    for (const auto &g : input.snippetLibrary.groups)
        groupById.insert(g.id, &g);

    QHash<QString, QString> legacyGroups;
    for (const auto &fg : input.snippetLibrary.files) {
        const QString k = scopeKey(fg.profileId, fg.database, fg.schema) + QChar(0x1f) + fg.fileName.toLower();
        legacyGroups.insert(k, fg.groupId);
    }

    for (const auto &entry : index.entries) {
        const QString rel = normalizeRel(entry.relativePath);
        if (rel.isEmpty())
            continue;
        const int slash = rel.lastIndexOf(QLatin1Char('/'));
        const QString fileName = slash >= 0 ? rel.mid(slash + 1) : rel;

        QueryLibraryRepoEntryMeta meta;
        meta.relativePath = rel;
        meta.displayName = fileName;
        meta.profileId = entry.profileId;
        meta.database = entry.database;
        meta.schema = entry.schema;

        if (!entry.profileId.isEmpty() && profileById.contains(entry.profileId)) {
            const auto *prof = profileById.value(entry.profileId);
            meta.bound = true;
            meta.connectionName = prof->name.isEmpty() ? prof->id : prof->name;
            meta.driver = prof->driver;
        } else {
            meta.bound = false;
            meta.connectionName = quesail::trText(QStringLiteral("未绑定"));
        }

        QString groupId = entry.groupId;
        if (groupId.isEmpty() && !entry.profileId.isEmpty()) {
            const QString k = scopeKey(entry.profileId, entry.database, entry.schema) + QChar(0x1f) + fileName.toLower();
            groupId = legacyGroups.value(k);
        }
        QSet<QString> visited;
        QString curId = groupId;
        while (!curId.isEmpty() && !visited.contains(curId) && groupById.contains(curId)) {
            visited.insert(curId);
            const auto *g = groupById.value(curId);
            meta.groupChain.prepend(qMakePair(g->id, g->name));
            curId = g->parentId;
        }
        out.insert(rel, std::move(meta));
    }
    return out;
}

QHash<QString, QueryLibraryRepoEntryMeta> resolveQueryLibraryRepoMetadata(
    const QString &dataDirectory,
    const QVector<quesail::ConnectionProfile> &profiles,
    const quesail::QuerySnippetLibrary &snippetLibrary,
    const MetadataController *metadata) {
    return resolveQueryLibraryRepoMetadataFromInput(
        dataDirectory, captureQueryLibraryMetadataInput(profiles, snippetLibrary, metadata));
}

int buildQueryLibraryRepoTree(QTreeWidget *tree,
                              const QString &repoRoot,
                              const QVector<quesail::GitRepoTreeEntry> &entries,
                              const QHash<QString, QueryLibraryRepoEntryMeta> &metaByRel,
                              const QString &searchQuery,
                              const QString &filterMode,
                              bool preserveExpanded,
                              const QSet<QString> &expandedDirs) {
    if (!tree)
        return 0;

    const auto &c = quesail::activeThemeSpec().colors;
    const QColor warningColor(c.warning);
    const QColor dangerColor(c.danger);
    const QColor successColor(c.success);
    const QIcon folderIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false);
    const QIcon queryIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Query, false);
    const QIcon docIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Document, false);
    const QIcon unboundIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Link, false);
    const QIcon dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
    QHash<int, QIcon> driverIconCache;
    auto iconForDriver = [&](quesail::DatabaseKind drv) -> QIcon {
        const int key = static_cast<int>(drv);
        auto it = driverIconCache.find(key);
        if (it == driverIconCache.end())
            it = driverIconCache.insert(key, quesail::ui::databaseIcon(drv));
        return it.value();
    };

    const QString query = searchQuery.trimmed();
    QHash<QString, QTreeWidgetItem *> virtualDirs;
    QHash<QString, bool> virtualDirty;
    QHash<QString, int> nodeSortRank; // 0=bound conn, 1=unbound, 2=other file
    QList<QTreeWidgetItem *> connNodes;
    QList<QTreeWidgetItem *> extraRootFiles;
    int visibleItemCount = 0;

    auto ensureVirtualDir = [&](const QString &relKey, QTreeWidgetItem *parentItem,
                                const QString &label, const QIcon &icon,
                                const QString &pid, const QString &db,
                                const QString &sc, const QString &groupId,
                                int rootRank) -> QTreeWidgetItem * {
        if (auto *existing = virtualDirs.value(relKey))
            return existing;
        auto *item = new QTreeWidgetItem();
        item->setText(0, label);
        item->setToolTip(0, label);
        item->setIcon(0, icon);
        item->setData(0, kRoleAbsPath, QString());
        item->setData(0, kRoleRelPath, relKey);
        item->setData(0, kRoleIsDir, true);
        item->setData(0, kRoleLineCount, -1);
        item->setData(0, kRoleIsVirtualDir, true);
        item->setData(0, kRoleVirtualProfileId, pid);
        item->setData(0, kRoleVirtualDatabase, db);
        item->setData(0, kRoleVirtualSchema, sc);
        item->setData(0, kRoleVirtualGroupId, groupId);
        if (parentItem) {
            parentItem->addChild(item);
        } else {
            connNodes.append(item);
            nodeSortRank.insert(relKey, rootRank);
        }
        virtualDirs.insert(relKey, item);
        ++visibleItemCount;
        return item;
    };

    auto markAncestorsDirty = [&](const QString &leafContainerKey) {
        QString cur = leafContainerKey;
        while (!cur.isEmpty()) {
            virtualDirty.insert(cur, true);
            const int slash = cur.lastIndexOf(QLatin1Char('/'));
            if (slash <= 0)
                break;
            cur = cur.left(slash);
        }
    };

    for (const auto &e : entries) {
        if (e.isDir)
            continue;
        if (filterMode == QLatin1String("sql") && !e.isSql)
            continue;
        if (filterMode == QLatin1String("dirty") && e.statusCode.isEmpty())
            continue;

        const QString rel = normalizeRel(e.relativePath);
        const int slash = rel.lastIndexOf(QLatin1Char('/'));
        const QString fileName = slash >= 0 ? rel.mid(slash + 1) : rel;

        const auto metaIt = metaByRel.constFind(rel);
        const bool isIndexedSql = (e.isSql && metaIt != metaByRel.constEnd());

        if (!query.isEmpty()) {
            bool matched = rel.contains(query, Qt::CaseInsensitive) ||
                           fileName.contains(query, Qt::CaseInsensitive);
            if (!matched && isIndexedSql) {
                const auto &m = metaIt.value();
                matched = m.connectionName.contains(query, Qt::CaseInsensitive) ||
                          m.database.contains(query, Qt::CaseInsensitive) ||
                          m.schema.contains(query, Qt::CaseInsensitive);
                if (!matched) {
                    for (const auto &g : m.groupChain) {
                        if (g.second.contains(query, Qt::CaseInsensitive)) {
                            matched = true;
                            break;
                        }
                    }
                }
            }
            if (!matched)
                continue;
        }

        QTreeWidgetItem *parentItem = nullptr;
        QString parentRelKey;
        QString logicalTip;

        if (isIndexedSql) {
            const auto &m = metaIt.value();
            const QString connSeg = m.bound ? sanitizeKeySegment(m.profileId) : QStringLiteral("__unbound__");
            const QString connKey = QStringLiteral("__ql__/") + connSeg;
            QStringList logicalParts;
            logicalParts.append(m.connectionName);
            parentItem = ensureVirtualDir(
                connKey, nullptr, m.connectionName,
                m.bound ? iconForDriver(m.driver) : unboundIcon,
                m.bound ? m.profileId : QString(), QString(), QString(), QString(),
                m.bound ? 0 : 1);
            parentRelKey = connKey;

            const QString dbLabel = scopeLabelFor(m.database, m.schema);
            if (!dbLabel.isEmpty()) {
                const QString dbKey = parentRelKey + QLatin1Char('/') + sanitizeKeySegment(scopeKey(m.profileId, m.database, m.schema));
                logicalParts.append(dbLabel);
                parentItem = ensureVirtualDir(
                    dbKey, parentItem, dbLabel, dbIcon,
                    m.bound ? m.profileId : QString(), m.database, m.schema, QString(), 0);
                parentRelKey = dbKey;
            }

            for (const auto &g : m.groupChain) {
                const QString gKey = parentRelKey + QStringLiteral("/g_") + sanitizeKeySegment(g.first);
                logicalParts.append(g.second);
                parentItem = ensureVirtualDir(
                    gKey, parentItem, g.second, folderIcon,
                    m.bound ? m.profileId : QString(), m.database, m.schema, g.first, 0);
                parentRelKey = gKey;
            }
            logicalParts.append(fileName);
            logicalTip = logicalParts.join(QStringLiteral(" / ")) + QLatin1Char('\n') + rel;
        } else {
            logicalTip = rel;
        }

        auto *item = new QTreeWidgetItem();
        QString label = fileName;
        if (!e.statusCode.isEmpty())
            label += QStringLiteral("  [%1]").arg(e.statusCode);
        item->setText(0, label);
        item->setToolTip(0, logicalTip);
        item->setData(0, kRoleAbsPath, e.absolutePath.isEmpty() ? (repoRoot + QLatin1Char('/') + rel) : e.absolutePath);
        item->setData(0, kRoleRelPath, rel);
        item->setData(0, kRoleIsDir, false);
        item->setData(0, kRoleStatus, e.statusCode);
        item->setData(0, kRoleStaged, e.staged);
        item->setData(0, kRoleUnstaged, e.unstaged);
        item->setData(0, kRoleLineCount, e.lineCount);
        item->setData(0, kRoleIsVirtualDir, false);
        item->setIcon(0, e.isSql ? queryIcon : docIcon);
        if (!e.statusCode.isEmpty()) {
            item->setForeground(0, tintForStatus(e.statusCode, warningColor, dangerColor, successColor));
            if (!parentRelKey.isEmpty())
                markAncestorsDirty(parentRelKey);
        }

        if (parentItem)
            parentItem->addChild(item);
        else
            extraRootFiles.append(item);
        ++visibleItemCount;
    }

    for (auto it = virtualDirty.cbegin(); it != virtualDirty.cend(); ++it) {
        if (auto *dirItem = virtualDirs.value(it.key()))
            dirItem->setForeground(0, warningColor);
    }

    std::function<void(QTreeWidgetItem *)> sortChildrenRecursive = [&](QTreeWidgetItem *node) {
        const int n = node->childCount();
        if (n <= 1) {
            if (n == 1 && node->child(0)->data(0, kRoleIsDir).toBool())
                sortChildrenRecursive(node->child(0));
            return;
        }
        QList<QTreeWidgetItem *> kids = node->takeChildren();
        std::sort(kids.begin(), kids.end(), [](QTreeWidgetItem *a, QTreeWidgetItem *b) {
            const bool aDir = a->data(0, kRoleIsDir).toBool();
            const bool bDir = b->data(0, kRoleIsDir).toBool();
            if (aDir != bDir)
                return aDir;
            return QString::compare(a->text(0), b->text(0), Qt::CaseInsensitive) < 0;
        });
        for (QTreeWidgetItem *kid : kids) {
            if (kid->data(0, kRoleIsDir).toBool())
                sortChildrenRecursive(kid);
        }
        node->addChildren(kids);
    };

    std::sort(connNodes.begin(), connNodes.end(), [&](QTreeWidgetItem *a, QTreeWidgetItem *b) {
        const int ra = nodeSortRank.value(a->data(0, kRoleRelPath).toString(), 0);
        const int rb = nodeSortRank.value(b->data(0, kRoleRelPath).toString(), 0);
        if (ra != rb)
            return ra < rb;
        return QString::compare(a->text(0), b->text(0), Qt::CaseInsensitive) < 0;
    });
    std::sort(extraRootFiles.begin(), extraRootFiles.end(), [](QTreeWidgetItem *a, QTreeWidgetItem *b) {
        return QString::compare(a->text(0), b->text(0), Qt::CaseInsensitive) < 0;
    });

    for (QTreeWidgetItem *cn : connNodes)
        sortChildrenRecursive(cn);

    QList<QTreeWidgetItem *> topLevelItems;
    topLevelItems.reserve(int(connNodes.size()) + int(extraRootFiles.size()));
    for (QTreeWidgetItem *cn : connNodes)
        topLevelItems.append(cn);
    for (QTreeWidgetItem *ef : extraRootFiles)
        topLevelItems.append(ef);

    if (!topLevelItems.isEmpty())
        tree->addTopLevelItems(topLevelItems);

    if (!query.isEmpty() || filterMode == QLatin1String("dirty")) {
        if (visibleItemCount <= 500) {
            tree->expandAll();
        } else {
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
                tree->topLevelItem(i)->setExpanded(true);
        }
    } else if (preserveExpanded && !expandedDirs.isEmpty()) {
        for (const QString &rel : std::as_const(expandedDirs)) {
            if (QTreeWidgetItem *it = virtualDirs.value(rel))
                it->setExpanded(true);
        }
    } else {
        // Initial load: expand connection nodes, plus DB/Schema level when the tree is compact.
        const bool expandSecondLevel = (visibleItemCount <= 200);
        for (QTreeWidgetItem *cn : connNodes) {
            cn->setExpanded(true);
            if (expandSecondLevel) {
                for (int i = 0; i < cn->childCount(); ++i) {
                    QTreeWidgetItem *child = cn->child(i);
                    if (child && child->data(0, kRoleIsDir).toBool())
                        child->setExpanded(true);
                }
            }
        }
    }
    return visibleItemCount;
}

void updateQueryLibraryIndexOnRename(const QString &dataDirectory,
                                     const QString &repoRoot,
                                     const QString &oldAbsPath,
                                     const QString &newAbsPath) {
    if (!isQueryLibraryRepoPath(dataDirectory, repoRoot))
        return;
    const QString storePath = quesail::localStorePath(dataDirectory);
    if (storePath.trimmed().isEmpty())
        return;
    const QDir rootDir(canonicalOrCleanPath(repoRoot));
    const QString oldRel = normalizeRel(rootDir.relativeFilePath(canonicalOrCleanPath(oldAbsPath)));
    const QString newRel = normalizeRel(rootDir.relativeFilePath(canonicalOrCleanPath(newAbsPath)));
    if (oldRel.isEmpty() || newRel.isEmpty())
        return;
    const QString newName = QFileInfo(newAbsPath).completeBaseName();
    quesail::updateQueryLibraryIndex(storePath, [&](quesail::QueryLibraryIndex &index) {
        for (int i = 0; i < int(index.entries.size()); ++i) {
            if (normalizeRel(index.entries.at(i).relativePath) == oldRel) {
                index.entries[i].relativePath = newRel;
                if (!newName.isEmpty())
                    index.entries[i].name = newName;
                break;
            }
        }
    });
}

bool createScopedQueryLibraryFile(QWidget *parent,
                                  const QString &dataDirectory,
                                  const QString &profileId,
                                  const QString &database,
                                  const QString &schema,
                                  const QString &groupId,
                                  QString *outAbsPath,
                                  QString *outRelPath) {
    bool ok = false;
    QString name = QInputDialog::getText(parent, quesail::trText(QStringLiteral("新建 SQL 文件")),
                                         quesail::trText(QStringLiteral("文件名：")), QLineEdit::Normal,
                                         QStringLiteral("new_query.sql"), &ok).trimmed();
    if (!ok || name.isEmpty())
        return false;
    if (!name.contains(QLatin1Char('.')))
        name += QStringLiteral(".sql");

    const QString relPath = quesail::allocateQueryLibraryFilePath(dataDirectory, name);
    const QString fullPath = quesail::resolveQueryLibraryFilePath(dataDirectory, relPath);
    if (fullPath.isEmpty())
        return false;
    if (QFileInfo::exists(fullPath)) {
        quesail::ui::MessageDialog::warning(parent, quesail::trText(QStringLiteral("文件已存在")), fullPath);
        return false;
    }
    QFile f(fullPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        quesail::ui::MessageDialog::warning(parent, quesail::trText(QStringLiteral("创建失败")), f.errorString());
        return false;
    }
    f.close();

    const QString storePath = quesail::localStorePath(dataDirectory);
    const QString displayName = QFileInfo(fullPath).completeBaseName();
    quesail::registerQueryLibraryFile(
        dataDirectory, storePath, displayName, relPath,
        quesail::QueryLibraryScope{profileId, database, schema}, groupId);

    if (outAbsPath)
        *outAbsPath = fullPath;
    if (outRelPath)
        *outRelPath = relPath;
    return true;
}

void patchScriptRepoTreeGitStatus(QTreeWidget *tree,
                                    const QHash<QString, quesail::GitFileStatus> &statusByPath,
                                    const QSet<QString> &dirtyDirs) {
    if (!tree)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor warningColor(c.warning);
    const QColor dangerColor(c.danger);
    const QColor successColor(c.success);
    const QColor defaultColor(c.textPrimary);
    struct TreeUpdatesGuard {
        QWidget *w;
        explicit TreeUpdatesGuard(QWidget *widget) : w(widget) { w->setUpdatesEnabled(false); }
        ~TreeUpdatesGuard() { w->setUpdatesEnabled(true); }
    } guard(tree);
    const QSignalBlocker blocker(tree);
    bool anyChanged = false;
    std::function<bool(QTreeWidgetItem *)> patchItem = [&](QTreeWidgetItem *p) -> bool {
        bool anyDirty = false;
        const int n = p ? p->childCount() : tree->topLevelItemCount();
        for (int i = 0; i < n; ++i) {
            QTreeWidgetItem *it = p ? p->child(i) : tree->topLevelItem(i);
            if (!it || it->data(0, kRoleLazyPlaceholder).toBool())
                continue;
            const QString rel = it->data(0, kRoleRelPath).toString();
            if (it->data(0, kRoleIsDir).toBool()) {
                const bool childDirty = patchItem(it);
                const bool isDirty = it->data(0, kRoleIsVirtualDir).toBool()
                                         ? childDirty
                                         : (dirtyDirs.contains(rel) || childDirty);
                const QColor desired = isDirty ? warningColor : defaultColor;
                if (it->data(0, Qt::ForegroundRole).value<QColor>() != desired) {
                    it->setForeground(0, desired);
                    anyChanged = true;
                }
                anyDirty = anyDirty || isDirty;
                continue;
            }
            const int slash = rel.lastIndexOf(QLatin1Char('/'));
            const QString fileName = slash >= 0 ? rel.mid(slash + 1) : rel;
            const QString curStatus = it->data(0, kRoleStatus).toString();
            const bool curStaged = it->data(0, kRoleStaged).toBool();
            const bool curUnstaged = it->data(0, kRoleUnstaged).toBool();
            if (auto st = statusByPath.constFind(rel); st != statusByPath.constEnd()) {
                if (curStatus != st->statusCode || curStaged != st->staged || curUnstaged != st->unstaged) {
                    it->setText(0, fileName + QStringLiteral("  [%1]").arg(st->statusCode));
                    it->setData(0, kRoleStatus, st->statusCode);
                    it->setData(0, kRoleStaged, st->staged);
                    it->setData(0, kRoleUnstaged, st->unstaged);
                    it->setForeground(0, tintForStatus(st->statusCode, warningColor, dangerColor, successColor));
                    anyChanged = true;
                }
                anyDirty = true;
            } else if (!curStatus.isEmpty() || curStaged || curUnstaged) {
                it->setText(0, fileName);
                it->setData(0, kRoleStatus, QString());
                it->setData(0, kRoleStaged, false);
                it->setData(0, kRoleUnstaged, false);
                it->setForeground(0, defaultColor);
                anyChanged = true;
            }
        }
        return anyDirty;
    };
    patchItem(nullptr);
    if (anyChanged && tree->viewport())
        tree->viewport()->update();
}

namespace {
class ScriptRepoItemDelegate final : public QStyledItemDelegate {
public:
    explicit ScriptRepoItemDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override {
        return QSize(0, qMax(20, option.fontMetrics.height() + 5));
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        const bool isDir = index.data(kRoleIsDir).toBool();
        const int lines = index.data(kRoleLineCount).toInt();
        if (isDir || lines < 0) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        const std::uint64_t themeGen = quesail::activeThemeGeneration();
        if (themeGen != cachedThemeGen_) {
            const auto &c = quesail::activeThemeSpec().colors;
            textPrimary_ = QColor(c.textPrimary);
            textSelected_ = QColor(c.textSelected);
            textSecondary_ = QColor(c.textSecondary);
            textMuted_ = QColor(c.textMuted);
            cachedThemeGen_ = themeGen;
        }
        const int lang = static_cast<int>(quesail::currentUiLanguage());
        if (lang != cachedLang_) {
            lineFmt_ = quesail::trText(QStringLiteral("%1 行"));
            cachedLang_ = lang;
        }

        QStyleOptionViewItem opt(option);
        initStyleOption(&opt, index);
        const QString baseFontKey = opt.font.key();
        if (baseFontKey != cachedBaseFontKey_) {
            subFont_ = opt.font;
            const qreal basePt = subFont_.pointSizeF() > 0.0
                                     ? subFont_.pointSizeF()
                                     : (subFont_.pixelSize() > 0 ? subFont_.pixelSize() * 72.0 / 96.0 : 12.0);
            subFont_.setPointSizeF(qMax(8.5, basePt - 1.0));
            subFm_ = QFontMetrics(subFont_);
            cachedBaseFontKey_ = baseFontKey;
        }

        const QString fullText = opt.text;
        const QString sub = lineFmt_.arg(lines);
        const int subWidth = subFm_.horizontalAdvance(sub);

        const QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
        opt.text.clear();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget);
        const bool selected = opt.state.testFlag(QStyle::State_Selected);

        painter->save();
        const int availMain = qMax(0, textRect.width() - subWidth - 10);
        const QString elided = opt.fontMetrics.elidedText(fullText, Qt::ElideRight, availMain);
        QColor mainColor = selected ? textSelected_ : index.data(Qt::ForegroundRole).value<QColor>();
        if (!mainColor.isValid())
            mainColor = textPrimary_;
        painter->setPen(mainColor);
        painter->setFont(opt.font);
        painter->drawText(QRect(textRect.left(), textRect.top(), availMain, textRect.height()),
                          Qt::AlignVCenter | Qt::AlignLeft, elided);

        painter->setFont(subFont_);
        painter->setPen(selected ? textSecondary_ : textMuted_);
        painter->drawText(QRect(textRect.right() - subWidth, textRect.top(), subWidth, textRect.height()),
                          Qt::AlignVCenter | Qt::AlignRight, sub);
        painter->restore();
    }

private:
    mutable std::uint64_t cachedThemeGen_ = 0;
    mutable QColor textPrimary_;
    mutable QColor textSelected_;
    mutable QColor textSecondary_;
    mutable QColor textMuted_;
    mutable int cachedLang_ = -1;
    mutable QString lineFmt_;
    mutable QString cachedBaseFontKey_;
    mutable QFont subFont_;
    mutable QFontMetrics subFm_{QFont()};
};
} // namespace

QStyledItemDelegate *createScriptRepoItemDelegate(QObject *parent) {
    return new ScriptRepoItemDelegate(parent);
}

namespace {

QTreeWidgetItem *makeLazyPlaceholderItem() {
    auto *dummy = new QTreeWidgetItem();
    dummy->setData(0, kRoleLazyPlaceholder, true);
    dummy->setData(0, kRoleLineCount, -1);
    return dummy;
}

QTreeWidgetItem *makeFsTreeItem(const quesail::GitRepoTreeEntry &e,
                                const QString &repoRoot,
                                const QIcon &folderIcon,
                                const QIcon &queryIcon,
                                const QIcon &docIcon,
                                const QColor &warningColor,
                                const QColor &dangerColor,
                                const QColor &successColor) {
    const int slash = e.relativePath.lastIndexOf(QLatin1Char('/'));
    const QString name = slash > 0 ? e.relativePath.mid(slash + 1) : e.relativePath;
    auto *item = new QTreeWidgetItem();
    if (e.isDir) {
        item->setText(0, name);
        item->setData(0, kRoleAbsPath, e.absolutePath.isEmpty() ? (repoRoot + QLatin1Char('/') + e.relativePath) : e.absolutePath);
        item->setData(0, kRoleRelPath, e.relativePath);
        item->setData(0, kRoleIsDir, true);
        item->setData(0, kRoleLineCount, -1);
        item->setIcon(0, folderIcon);
        if (e.hasDirtyChild)
            item->setForeground(0, warningColor);
    } else {
        QString label = name;
        if (!e.statusCode.isEmpty())
            label += QStringLiteral("  [%1]").arg(e.statusCode);
        item->setText(0, label);
        item->setToolTip(0, e.relativePath);
        item->setData(0, kRoleAbsPath, e.absolutePath.isEmpty() ? (repoRoot + QLatin1Char('/') + e.relativePath) : e.absolutePath);
        item->setData(0, kRoleRelPath, e.relativePath);
        item->setData(0, kRoleIsDir, false);
        item->setData(0, kRoleStatus, e.statusCode);
        item->setData(0, kRoleStaged, e.staged);
        item->setData(0, kRoleUnstaged, e.unstaged);
        item->setData(0, kRoleLineCount, e.lineCount);
        item->setIcon(0, e.isSql ? queryIcon : docIcon);
        if (!e.statusCode.isEmpty())
            item->setForeground(0, tintForStatus(e.statusCode, warningColor, dangerColor, successColor));
    }
    return item;
}

} // namespace

QHash<QString, QVector<int>> indexRepoEntriesByParentDir(
    const QVector<quesail::GitRepoTreeEntry> &entries,
    const QString &filterMode) {
    QHash<QString, QVector<int>> map;
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        if (!e.isDir && filterMode == QLatin1String("sql") && !e.isSql)
            continue;
        if (!e.isDir && filterMode == QLatin1String("dirty") && e.statusCode.isEmpty())
            continue;
        const int slash = e.relativePath.lastIndexOf(QLatin1Char('/'));
        const QString parentRel = slash > 0 ? e.relativePath.left(slash) : QString();
        map[parentRel].append(i);
    }
    for (auto it = map.begin(); it != map.end(); ++it) {
        auto &indices = it.value();
        std::sort(indices.begin(), indices.end(), [&](int a, int b) {
            const auto &ea = entries.at(a);
            const auto &eb = entries.at(b);
            if (ea.isDir != eb.isDir)
                return ea.isDir;
            return QString::compare(ea.relativePath, eb.relativePath, Qt::CaseInsensitive) < 0;
        });
    }
    return map;
}

bool populateLazyRepoDirChildren(QTreeWidgetItem *dirItem,
                                 const QString &repoRoot,
                                 const QVector<quesail::GitRepoTreeEntry> &entries,
                                 const QHash<QString, QVector<int>> &childrenByDir,
                                 const QString &) {
    if (!dirItem || dirItem->childCount() != 1 ||
        !dirItem->child(0)->data(0, kRoleLazyPlaceholder).toBool()) {
        return false;
    }
    delete dirItem->takeChild(0);

    const QString relDir = dirItem->data(0, kRoleRelPath).toString();
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor warningColor(c.warning), dangerColor(c.danger), successColor(c.success);
    const QIcon folderIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false);
    const QIcon queryIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Query, false);
    const QIcon docIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Document, false);

    QList<QTreeWidgetItem *> kids;
    const QVector<int> childIndices = childrenByDir.value(relDir);
    kids.reserve(int(childIndices.size()));
    for (int idx : childIndices) {
        if (idx < 0 || idx >= int(entries.size()))
            continue;
        const auto &e = entries.at(idx);
        QTreeWidgetItem *child = makeFsTreeItem(
            e, repoRoot, folderIcon, queryIcon, docIcon, warningColor, dangerColor, successColor);
        if (e.isDir && !childrenByDir.value(e.relativePath).isEmpty())
            child->addChild(makeLazyPlaceholderItem());
        kids.append(child);
    }
    if (!kids.isEmpty())
        dirItem->addChildren(kids);
    return true;
}

int buildFilesystemRepoTree(QTreeWidget *tree,
                            const QString &repoRoot,
                            const QVector<quesail::GitRepoTreeEntry> &entries,
                            const QHash<QString, QVector<int>> &childrenByDir,
                            const QString &searchQuery,
                            const QString &filterMode,
                            bool preserveExpanded,
                            const QSet<QString> &expandedDirs) {
    if (!tree)
        return 0;

    const auto &c = quesail::activeThemeSpec().colors;
    const QColor warningColor(c.warning), dangerColor(c.danger), successColor(c.success);
    const QIcon folderIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false);
    const QIcon queryIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Query, false);
    const QIcon docIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Document, false);

    const bool useLazy = searchQuery.isEmpty() &&
                         filterMode != QLatin1String("dirty") &&
                         int(entries.size()) > 30 &&
                         !childrenByDir.isEmpty();
    if (useLazy) {
        int visibleCount = 0;
        std::function<QList<QTreeWidgetItem *>(const QString &)> buildLevel = [&](const QString &parentRel) {
            QList<QTreeWidgetItem *> list;
            const QVector<int> indices = childrenByDir.value(parentRel);
            list.reserve(int(indices.size()));
            for (int idx : indices) {
                if (idx < 0 || idx >= int(entries.size()))
                    continue;
                const auto &e = entries.at(idx);
                QTreeWidgetItem *item = makeFsTreeItem(
                    e, repoRoot, folderIcon, queryIcon, docIcon, warningColor, dangerColor, successColor);
                ++visibleCount;
                if (e.isDir && !childrenByDir.value(e.relativePath).isEmpty()) {
                    if (preserveExpanded && expandedDirs.contains(e.relativePath)) {
                        item->addChildren(buildLevel(e.relativePath));
                        item->setExpanded(true);
                    } else {
                        item->addChild(makeLazyPlaceholderItem());
                    }
                }
                list.append(item);
            }
            return list;
        };
        const QList<QTreeWidgetItem *> topLevel = buildLevel(QString());
        if (!topLevel.isEmpty())
            tree->addTopLevelItems(topLevel);
        return visibleCount;
    }

    QList<QTreeWidgetItem *> topLevelItems;
    QHash<QString, QTreeWidgetItem *> dirItems;
    QHash<QString, bool> dirtyDirMap;
    int visibleItemCount = 0;
    for (const auto &e : entries) {
        if (e.isDir && e.hasDirtyChild)
            dirtyDirMap.insert(e.relativePath, true);
    }
    std::function<QTreeWidgetItem *(const QString &)> ensureDir = [&](const QString &relDir) -> QTreeWidgetItem * {
        if (relDir.isEmpty())
            return nullptr;
        if (auto *existing = dirItems.value(relDir))
            return existing;
        const int slash = relDir.lastIndexOf(QLatin1Char('/'));
        const QString parentRel = slash > 0 ? relDir.left(slash) : QString();
        const QString name = slash > 0 ? relDir.mid(slash + 1) : relDir;
        QTreeWidgetItem *parentItem = ensureDir(parentRel);
        auto *item = new QTreeWidgetItem();
        item->setText(0, name);
        item->setData(0, kRoleAbsPath, repoRoot + QLatin1Char('/') + relDir);
        item->setData(0, kRoleRelPath, relDir);
        item->setData(0, kRoleIsDir, true);
        item->setData(0, kRoleLineCount, -1);
        item->setIcon(0, folderIcon);
        if (dirtyDirMap.contains(relDir))
            item->setForeground(0, warningColor);
        if (parentItem)
            parentItem->addChild(item);
        else
            topLevelItems.append(item);
        dirItems.insert(relDir, item);
        ++visibleItemCount;
        return item;
    };

    for (const auto &e : entries) {
        if (e.isDir) {
            if (searchQuery.isEmpty() && filterMode == QLatin1String("all"))
                ensureDir(e.relativePath);
            continue;
        }
        if (filterMode == QLatin1String("sql") && !e.isSql)
            continue;
        if (filterMode == QLatin1String("dirty") && e.statusCode.isEmpty())
            continue;
        if (!searchQuery.isEmpty() && !e.relativePath.contains(searchQuery, Qt::CaseInsensitive))
            continue;

        const int slash = e.relativePath.lastIndexOf(QLatin1Char('/'));
        const QString parentRel = slash > 0 ? e.relativePath.left(slash) : QString();
        QTreeWidgetItem *parentItem = ensureDir(parentRel);
        QTreeWidgetItem *item = makeFsTreeItem(
            e, repoRoot, folderIcon, queryIcon, docIcon, warningColor, dangerColor, successColor);
        if (parentItem)
            parentItem->addChild(item);
        else
            topLevelItems.append(item);
        ++visibleItemCount;
    }

    if (!topLevelItems.isEmpty())
        tree->addTopLevelItems(topLevelItems);

    if (!searchQuery.isEmpty() || filterMode == QLatin1String("dirty")) {
        if (visibleItemCount <= 500) {
            tree->expandAll();
        } else {
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
                tree->topLevelItem(i)->setExpanded(true);
        }
    } else if (preserveExpanded && !expandedDirs.isEmpty()) {
        for (const QString &rel : std::as_const(expandedDirs)) {
            if (QTreeWidgetItem *it = dirItems.value(rel))
                it->setExpanded(true);
        }
    }
    return visibleItemCount;
}

} // namespace quesail::desktop

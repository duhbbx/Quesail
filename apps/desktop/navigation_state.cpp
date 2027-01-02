#include "navigation_pane.hpp"
#include "navigation_pane_roles.hpp"
#include "components.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTimer>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <algorithm>

namespace {
constexpr int kMaxRestorePaths = 64;
constexpr int kMaxRestoreDepth = 10;

bool isAutoRestorableProfile(const quesail::ConnectionProfile &p) {
    return p.driver != quesail::DatabaseKind::Ssh &&
           !quesail::isCommProtocol(p.driver) &&
           !quesail::isObjectStorage(p.driver) &&
           !quesail::isInfraService(p.driver);
}

bool isLocalExpandableKind(const QString &kind) {
    return kind == QLatin1String("tableGroup") ||
           kind == QLatin1String("favoriteTables") ||
           kind == QLatin1String("querySnippets") ||
           kind == QLatin1String("snippetGroup");
}

QJsonObject serializeStep(const quesail::CatalogNode &node) {
    QJsonObject obj;
    obj.insert(QStringLiteral("kind"), node.kind);
    if (!node.database.isEmpty()) obj.insert(QStringLiteral("database"), node.database);
    if (!node.schema.isEmpty()) obj.insert(QStringLiteral("schema"), node.schema);
    if (!node.object.isEmpty()) obj.insert(QStringLiteral("object"), node.object);
    if (!node.key.isEmpty()) obj.insert(QStringLiteral("key"), node.key);
    if (!node.name.isEmpty()) obj.insert(QStringLiteral("name"), node.name);
    return obj;
}

std::optional<quesail::CatalogNode> deserializeStep(const QJsonObject &obj) {
    const QString kind = obj.value(QStringLiteral("kind")).toString();
    if (kind.isEmpty()) return {};
    quesail::CatalogNode node;
    node.kind = kind;
    node.database = obj.value(QStringLiteral("database")).toString();
    node.schema = obj.value(QStringLiteral("schema")).toString();
    node.object = obj.value(QStringLiteral("object")).toString();
    node.key = obj.value(QStringLiteral("key")).toString();
    node.name = obj.value(QStringLiteral("name")).toString();
    return node;
}

bool allAncestorsExpandedAndVisible(const QTreeWidgetItem *item) {
    for (auto *cur = item; cur; cur = cur->parent()) {
        if (cur->isHidden()) return false;
        if (cur != item && !cur->isExpanded()) return false;
    }
    return item != nullptr;
}

bool hasExpandedCatalogChild(const QTreeWidgetItem *item) {
    for (int i = 0; i < item->childCount(); ++i) {
        const auto *child = item->child(i);
        if (!child || child->isHidden() || !child->isExpanded()) continue;
        if (child->data(0, CatalogRole).isValid()) return true;
    }
    return false;
}

QJsonArray buildPathSteps(const QTreeWidgetItem *item, const QString &profileId) {
    QVector<quesail::CatalogNode> steps;
    for (const auto *cur = item; cur && cur->data(0, ProfileRole).toString() == profileId; cur = cur->parent()) {
        const auto data = cur->data(0, CatalogRole);
        if (!data.isValid()) continue;
        const auto node = data.value<quesail::CatalogNode>();
        if (node.kind == QLatin1String("connection")) break;
        steps.prepend(node);
    }
    QJsonArray arr;
    for (const auto &s : steps) arr.append(serializeStep(s));
    return arr;
}

bool isCategoryFolderKind(const QString &kind) {
    static const QSet<QString> folders{
        QStringLiteral("tables"), QStringLiteral("views"), QStringLiteral("materializedViews"),
        QStringLiteral("functions"), QStringLiteral("procedures"), QStringLiteral("packages"),
        QStringLiteral("triggers"), QStringLiteral("sequences"), QStringLiteral("types"),
        QStringLiteral("events"), QStringLiteral("indexes"), QStringLiteral("constraints"),
        QStringLiteral("columns"), QStringLiteral("foreignKeys"), QStringLiteral("partitions"),
        QStringLiteral("synonyms"), QStringLiteral("domains"), QStringLiteral("exceptions"), QStringLiteral("extensions"),
        QStringLiteral("collations"), QStringLiteral("foreignTables"), QStringLiteral("rules"),
        QStringLiteral("favoriteTables"), QStringLiteral("querySnippets"),
        QStringLiteral("queryLibrary"), QStringLiteral("databases"), QStringLiteral("schemas"),
        QStringLiteral("systemObjects")
    };
    return folders.contains(kind);
}

QTreeWidgetItem *matchRestoreChild(QTreeWidgetItem *parent, const quesail::CatalogNode &step) {
    QTreeWidgetItem *fallback = nullptr;
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        if (!child || child->isHidden()) continue;
        const auto data = child->data(0, CatalogRole);
        if (!data.isValid()) continue;
        const auto node = data.value<quesail::CatalogNode>();
        if (node.kind != step.kind) continue;
        if (step.kind == QLatin1String("database") || step.kind == QLatin1String("redisDatabase")) {
            if (node.database == step.database) return child;
            continue;
        }
        if (step.kind == QLatin1String("schema")) {
            if (node.database == step.database && node.schema == step.schema) return child;
            continue;
        }
        if (isCategoryFolderKind(step.kind)) {
            if (node.database == step.database && node.schema == step.schema && node.object == step.object)
                return child;
            if (!fallback) fallback = child;
            continue;
        }
        if (!step.key.isEmpty()) {
            if (node.key == step.key) return child;
            continue;
        }
        if (node.object == step.object && (step.name.isEmpty() || node.name == step.name))
            return child;
    }
    return fallback;
}

bool isSameOrDescendant(const QTreeWidgetItem *item, const QTreeWidgetItem *ancestor) {
    for (auto *cur = item; cur; cur = cur->parent())
        if (cur == ancestor) return true;
    return false;
}

bool pathStartsWith(const QVector<quesail::CatalogNode> &path,
                    const QVector<quesail::CatalogNode> &prefix) {
    if (path.size() < prefix.size()) return false;
    for (int i = 0; i < prefix.size(); ++i) {
        const auto &a = path[i];
        const auto &b = prefix[i];
        if (a.kind != b.kind || a.database != b.database || a.schema != b.schema ||
            a.object != b.object || a.key != b.key)
            return false;
    }
    return true;
}

QTreeWidgetItem *findGroupItem(quesail::ui::ObjectTree *tree, const QString &groupId) {
    if (!tree || groupId.isEmpty()) return nullptr;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto *item = tree->topLevelItem(i);
        if (item && item->data(0, GroupRole).toString() == groupId) return item;
    }
    return nullptr;
}
} // namespace

void NavigationPane::setSilentCredentialLoader(CredentialPrompt loader) {
    silentCredentialLoader_ = std::move(loader);
}

bool NavigationPane::navigationRestoreActive() const {
    return navigationRestore_.has_value();
}

void NavigationPane::cancelNavigationRestore() {
    navigationRestore_.reset();
}

QJsonObject NavigationPane::captureNavigationState() const {
    QJsonObject groupsObj;
    if (tree_) {
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            auto *item = tree_->topLevelItem(i);
            if (!item || !isConnectionGroup(item)) continue;
            const QString gid = item->data(0, GroupRole).toString();
            if (!gid.isEmpty()) groupsObj.insert(gid, item->isExpanded());
        }
    }

    QJsonArray expandedArr;
    if (tree_) {
        for (QTreeWidgetItemIterator it(tree_); *it && expandedArr.size() < kMaxRestorePaths; ++it) {
            auto *item = *it;
            if (!item->isExpanded() || !allAncestorsExpandedAndVisible(item)) continue;
            const auto data = item->data(0, CatalogRole);
            if (!data.isValid()) continue;
            const QString profileId = item->data(0, ProfileRole).toString();
            if (profileId.isEmpty()) continue;
            const auto pIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                          [&](const auto &p) { return p.id == profileId; });
            if (pIt == profiles_.cend() || !isAutoRestorableProfile(*pIt)) continue;
            if (hasExpandedCatalogChild(item)) continue;
            const QJsonArray steps = buildPathSteps(item, profileId);
            if (steps.size() > kMaxRestoreDepth) continue;
            QJsonObject entry;
            entry.insert(QStringLiteral("profileId"), profileId);
            entry.insert(QStringLiteral("steps"), steps);
            expandedArr.append(entry);
        }
    }

    QJsonObject selectedObj;
    if (auto *cur = tree_ ? tree_->currentItem() : nullptr) {
        if (isConnectionGroup(cur)) {
            const QString gid = cur->data(0, GroupRole).toString();
            if (!gid.isEmpty()) selectedObj.insert(QStringLiteral("groupId"), gid);
        } else {
            const QString profileId = cur->data(0, ProfileRole).toString();
            if (!profileId.isEmpty()) {
                const QJsonArray steps = buildPathSteps(cur, profileId);
                if (steps.size() <= kMaxRestoreDepth) {
                    selectedObj.insert(QStringLiteral("profileId"), profileId);
                    selectedObj.insert(QStringLiteral("steps"), steps);
                }
            }
        }
    }

    const int scrollY = (tree_ && tree_->verticalScrollBar()) ? tree_->verticalScrollBar()->value() : 0;
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("groups"), groupsObj},
        {QStringLiteral("expanded"), expandedArr},
        {QStringLiteral("selected"), selectedObj},
        {QStringLiteral("scrollY"), scrollY}
    };
}

void NavigationPane::restoreNavigationState(const QJsonObject &state, const QString &mode) {
    cancelNavigationRestore();
    const QString normalized = normalizeRestoreNavigationState(mode);
    if (normalized == QLatin1String("off") || state.isEmpty() || !tree_)
        return;

    // Phase 1: synchronous group expanded/collapsed restoration (zero network).
    const QJsonObject groupsObj = state.value(QStringLiteral("groups")).toObject();
    {
        const QSignalBlocker blocker(tree_);
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            auto *item = tree_->topLevelItem(i);
            if (!item || !isConnectionGroup(item)) continue;
            const QString gid = item->data(0, GroupRole).toString();
            if (groupsObj.contains(gid))
                item->setExpanded(groupsObj.value(gid).toBool(true));
        }
    }

    const QJsonObject selectedObj = state.value(QStringLiteral("selected")).toObject();
    QString selectedGroupId = selectedObj.value(QStringLiteral("groupId")).toString();
    std::optional<NavigationRestorePath> selectedCatalog;
    if (selectedGroupId.isEmpty() && selectedObj.contains(QStringLiteral("profileId"))) {
        NavigationRestorePath sel;
        sel.profileId = selectedObj.value(QStringLiteral("profileId")).toString();
        const QJsonArray stepArr = selectedObj.value(QStringLiteral("steps")).toArray();
        bool valid = !sel.profileId.isEmpty() && stepArr.size() <= kMaxRestoreDepth;
        for (const auto &v : stepArr) {
            const auto step = deserializeStep(v.toObject());
            if (!step) { valid = false; break; }
            sel.steps.append(*step);
        }
        if (valid) selectedCatalog = std::move(sel);
    }

    if (!selectedGroupId.isEmpty()) {
        if (auto *g = findGroupItem(tree_, selectedGroupId)) {
            const QSignalBlocker blocker(tree_);
            tree_->setCurrentItem(g);
        }
    } else if (selectedCatalog && selectedCatalog->steps.isEmpty()) {
        if (auto *conn = connectionItem(selectedCatalog->profileId)) {
            const QSignalBlocker blocker(tree_);
            tree_->setCurrentItem(conn);
        }
    }

    const int scrollY = qMax(0, state.value(QStringLiteral("scrollY")).toInt(0));
    auto restoreScroll = [this, scrollY] {
        if (scrollY > 0 && tree_ && tree_->verticalScrollBar())
            tree_->verticalScrollBar()->setValue(scrollY);
    };

    if (normalized == QLatin1String("groups")) {
        if (scrollY > 0) QTimer::singleShot(0, this, restoreScroll);
        return;
    }

    // Phase 2: asynchronous silent reconnect and path expansion for mode == "full".
    NavigationRestoreState pending;
    pending.selectedGroupId = selectedGroupId;
    pending.selectedCatalog = std::move(selectedCatalog);
    pending.scrollY = scrollY;

    const QJsonArray expandedArr = state.value(QStringLiteral("expanded")).toArray();
    for (const auto &val : expandedArr) {
        if (pending.queue.size() >= kMaxRestorePaths) break;
        const QJsonObject obj = val.toObject();
        const QString profileId = obj.value(QStringLiteral("profileId")).toString();
        if (profileId.isEmpty()) continue;
        const auto pIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == profileId; });
        if (pIt == profiles_.cend() || !isAutoRestorableProfile(*pIt)) continue;
        auto *connItem = connectionItem(profileId);
        if (!connItem || (connItem->parent() && !connItem->parent()->isExpanded())) continue;
        const QJsonArray stepArr = obj.value(QStringLiteral("steps")).toArray();
        if (stepArr.size() > kMaxRestoreDepth) continue;
        NavigationRestorePath path;
        path.profileId = profileId;
        bool valid = true;
        for (const auto &sv : stepArr) {
            const auto step = deserializeStep(sv.toObject());
            if (!step) { valid = false; break; }
            path.steps.append(*step);
        }
        if (valid) pending.queue.append(std::move(path));
    }

    if (pending.queue.isEmpty()) {
        if (scrollY > 0) QTimer::singleShot(0, this, restoreScroll);
        return;
    }

    navigationRestore_ = std::move(pending);
    scheduleNavigationRestore(150);
}

void NavigationPane::scheduleNavigationRestore(int delayMs) {
    if (!navigationRestore_ || navigationRestore_->scheduled) return;
    navigationRestore_->scheduled = true;
    QTimer::singleShot(delayMs, this, [this] {
        if (!navigationRestore_) return;
        navigationRestore_->scheduled = false;
        advanceNavigationRestore();
    });
}

bool NavigationPane::expandCatalogForRestore(QTreeWidgetItem *item) {
    if (!item || !navigationRestore_) return false;
    const QString id = item->data(0, ProfileRole).toString();
    auto pIt = std::find_if(profiles_.begin(), profiles_.end(),
                            [&](const auto &p) { return p.id == id; });
    auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    if (pIt == profiles_.end() || !isAutoRestorableProfile(*pIt) ||
        quesail::checkMissingDriverForConnection(*pIt).reason != quesail::MissingDriverReason::None) {
        const QSignalBlocker blocker(tree_);
        item->setExpanded(false);
        navigationRestore_->waiting = QPersistentModelIndex();
        if (node.kind == QLatin1String("connection"))
            navigationRestore_->failedProfiles.insert(id);
        if (!navigationRestore_->queue.isEmpty() && navigationRestore_->queue.front().profileId == id)
            navigationRestore_->queue.removeFirst();
        return false;
    }
    if (!silentCredentialLoader_ || !silentCredentialLoader_(*pIt) || !index.isValid()) {
        const QSignalBlocker blocker(tree_);
        if (index.isValid()) item->setExpanded(false);
        navigationRestore_->waiting = QPersistentModelIndex();
        if (node.kind == QLatin1String("connection"))
            navigationRestore_->failedProfiles.insert(id);
        if (!navigationRestore_->queue.isEmpty() && navigationRestore_->queue.front().profileId == id)
            navigationRestore_->queue.removeFirst();
        return false;
    }
    node.tableProperties[QStringLiteral("catalogObjectLimit")] = effectiveCatalogLimit(id, node);
    const QString request = item->data(0, RequestRole).toString();
    if (service_.catalog(*pIt, node, request, false)) {
        catalogRequest_ = request;
        emit catalogActivityChanged();
        return true;
    }
    // Worker became busy right before dispatch; retry shortly.
    navigationRestore_->waiting = QPersistentModelIndex();
    navigationRestore_->attempted.remove(index);
    scheduleNavigationRestore(250);
    return true;
}

void NavigationPane::advanceNavigationRestore() {
    if (!navigationRestore_ || !tree_) return;
    if (navigationRestore_->waiting.isValid()) return;
    if (dialogOpen_ || menuOpen_ || service_.operationBusy() || service_.catalogBusy() ||
        !refreshRequest_.isEmpty()) {
        scheduleNavigationRestore(250);
        return;
    }

    while (!navigationRestore_->queue.isEmpty()) {
        const auto entry = navigationRestore_->queue.front();
        if (navigationRestore_->failedProfiles.contains(entry.profileId)) {
            navigationRestore_->queue.removeFirst();
            continue;
        }
        QTreeWidgetItem *current = connectionItem(entry.profileId);
        if (!current || (current->parent() && !current->parent()->isExpanded())) {
            navigationRestore_->queue.removeFirst();
            continue;
        }

        auto ensureExpandedOrLoad = [this, &entry](QTreeWidgetItem *nodeItem) -> int {
            // Returns: 0 = ready/expanded, 1 = async wait/defer (caller returns), -1 = abort entry.
            const auto node = nodeItem->data(0, CatalogRole).value<quesail::CatalogNode>();
            if (isLocalExpandableKind(node.kind)) {
                const QSignalBlocker blocker(tree_);
                nodeItem->setExpanded(true);
                return 0;
            }
            if (node.expandable && !nodeItem->data(0, LoadedRole).toBool()) {
                const QPersistentModelIndex index(tree_->indexFromItem(nodeItem));
                if (navigationRestore_->attempted.contains(index)) {
                    navigationRestore_->queue.removeFirst();
                    return -1;
                }
                navigationRestore_->attempted.insert(index);
                navigationRestore_->waiting = index;
                {
                    const QSignalBlocker blocker(tree_);
                    nodeItem->setExpanded(true);
                }
                if (expandCatalogForRestore(nodeItem))
                    return 1;
                return -1;
            }
            {
                const QSignalBlocker blocker(tree_);
                nodeItem->setExpanded(true);
            }
            return 0;
        };

        const int rootResult = ensureExpandedOrLoad(current);
        if (rootResult == 1) return;
        if (rootResult < 0) continue;

        bool entryAborted = false;
        for (const auto &step : entry.steps) {
            auto *child = matchRestoreChild(current, step);
            if (!child) {
                navigationRestore_->queue.removeFirst();
                entryAborted = true;
                break;
            }
            current = child;
            const int stepResult = ensureExpandedOrLoad(current);
            if (stepResult == 1) return;
            if (stepResult < 0) {
                entryAborted = true;
                break;
            }
        }
        if (!entryAborted && !navigationRestore_->queue.isEmpty())
            navigationRestore_->queue.removeFirst();
    }

    // Queue exhausted: restore selection (without stealing focus) and scroll position.
    if (navigationRestore_->selectedCatalog) {
        const auto &sel = *navigationRestore_->selectedCatalog;
        if (auto *target = connectionItem(sel.profileId)) {
            bool ok = true;
            for (const auto &step : sel.steps) {
                if (!target->data(0, LoadedRole).toBool()) { ok = false; break; }
                target = matchRestoreChild(target, step);
                if (!target) { ok = false; break; }
            }
            if (ok && target) {
                const QSignalBlocker blocker(tree_);
                tree_->setCurrentItem(target);
            }
        }
    } else if (!navigationRestore_->selectedGroupId.isEmpty()) {
        if (auto *g = findGroupItem(tree_, navigationRestore_->selectedGroupId)) {
            const QSignalBlocker blocker(tree_);
            tree_->setCurrentItem(g);
        }
    }

    const int scrollY = navigationRestore_->scrollY;
    navigationRestore_.reset();
    if (scrollY > 0) {
        QTimer::singleShot(0, this, [this, scrollY] {
            if (tree_ && tree_->verticalScrollBar())
                tree_->verticalScrollBar()->setValue(scrollY);
        });
    }
}

void NavigationPane::onNavigationRestoreCatalogLoaded(QTreeWidgetItem *) {
    if (!navigationRestore_) return;
    navigationRestore_->waiting = QPersistentModelIndex();
    scheduleNavigationRestore(0);
}

void NavigationPane::handleNavigationRestoreFailure(QTreeWidgetItem *item) {
    if (!item) return;
    const QString profileId = item->data(0, ProfileRole).toString();
    const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    {
        const QSignalBlocker blocker(tree_);
        qDeleteAll(item->takeChildren());
        item->setExpanded(false);
    }
    item->setData(0, LoadedRole, false);
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    if (navigationRestore_) {
        navigationRestore_->waiting = QPersistentModelIndex();
        if (node.kind == QLatin1String("connection"))
            navigationRestore_->failedProfiles.insert(profileId);
        if (!navigationRestore_->queue.isEmpty() &&
            navigationRestore_->queue.front().profileId == profileId) {
            navigationRestore_->queue.removeFirst();
        }
        scheduleNavigationRestore(0);
    }
    updateTreePresentation();
}

void NavigationPane::onNavigationItemCollapsedDuringRestore(QTreeWidgetItem *item) {
    if (!navigationRestore_ || !item) return;
    if (isConnectionGroup(item)) {
        QSet<QString> groupProfiles;
        for (int i = 0; i < item->childCount(); ++i) {
            if (auto *child = item->child(i)) {
                const QString id = child->data(0, ProfileRole).toString();
                if (!id.isEmpty()) groupProfiles.insert(id);
            }
        }
        for (auto it = navigationRestore_->queue.begin(); it != navigationRestore_->queue.end();) {
            if (groupProfiles.contains(it->profileId)) it = navigationRestore_->queue.erase(it);
            else ++it;
        }
        if (auto *waiting = itemFor(navigationRestore_->waiting); waiting && isSameOrDescendant(waiting, item))
            navigationRestore_->waiting = QPersistentModelIndex();
        return;
    }
    const QString profileId = item->data(0, ProfileRole).toString();
    if (profileId.isEmpty()) return;
    QVector<quesail::CatalogNode> prefix;
    for (auto *cur = item; cur && cur->data(0, ProfileRole).toString() == profileId; cur = cur->parent()) {
        const auto data = cur->data(0, CatalogRole);
        if (!data.isValid()) continue;
        const auto n = data.value<quesail::CatalogNode>();
        if (n.kind == QLatin1String("connection")) break;
        prefix.prepend(n);
    }
    for (auto it = navigationRestore_->queue.begin(); it != navigationRestore_->queue.end();) {
        if (it->profileId == profileId && pathStartsWith(it->steps, prefix))
            it = navigationRestore_->queue.erase(it);
        else
            ++it;
    }
    if (auto *waiting = itemFor(navigationRestore_->waiting); waiting && isSameOrDescendant(waiting, item))
        navigationRestore_->waiting = QPersistentModelIndex();
}

void NavigationPane::onNavigationConnectionClearedDuringRestore(const QString &profileId) {
    if (!navigationRestore_ || profileId.isEmpty()) return;
    for (auto it = navigationRestore_->queue.begin(); it != navigationRestore_->queue.end();) {
        if (it->profileId == profileId) it = navigationRestore_->queue.erase(it);
        else ++it;
    }
    if (navigationRestore_->waiting.isValid() &&
        navigationRestore_->waiting.data(ProfileRole).toString() == profileId) {
        navigationRestore_->waiting = QPersistentModelIndex();
    }
}

void NavigationPane::startStartupAutoConnect(const QStringList &profileIds) {
    startupAutoConnect_.reset();
    lastStartupAutoConnectFailureCount_ = 0;
    if (profileIds.isEmpty())
        return;
    StartupAutoConnectState state;
    state.queue = profileIds;
    startupAutoConnect_ = std::move(state);
    scheduleStartupAutoConnect(350);
}

bool NavigationPane::startupAutoConnectActive() const {
    return startupAutoConnect_.has_value();
}

int NavigationPane::startupAutoConnectFailureCount() const {
    return lastStartupAutoConnectFailureCount_;
}

bool NavigationPane::isStartupAutoConnectWaiting(const QTreeWidgetItem *item) const {
    if (!startupAutoConnect_ || !item || startupAutoConnect_->waitingProfileId.isEmpty())
        return false;
    return item->data(0, ProfileRole).toString() == startupAutoConnect_->waitingProfileId &&
           item->data(0, CatalogRole).value<quesail::CatalogNode>().kind == QLatin1String("connection");
}

void NavigationPane::cancelStartupAutoConnectForProfile(const QString &profileId) {
    if (!startupAutoConnect_ || profileId.isEmpty())
        return;
    startupAutoConnect_->queue.removeAll(profileId);
    if (startupAutoConnect_->waitingProfileId == profileId) {
        startupAutoConnect_->waitingProfileId.clear();
        scheduleStartupAutoConnect(0);
    }
}

void NavigationPane::scheduleStartupAutoConnect(int delayMs) {
    if (!startupAutoConnect_ || startupAutoConnect_->scheduled)
        return;
    startupAutoConnect_->scheduled = true;
    QTimer::singleShot(delayMs, this, [this] {
        if (!startupAutoConnect_)
            return;
        startupAutoConnect_->scheduled = false;
        advanceStartupAutoConnect();
    });
}

void NavigationPane::recordStartupAutoConnectFailure(QTreeWidgetItem *item,
                                                     const QString &profileName,
                                                     const QString &reason) {
    if (item && tree_) {
        {
            const QSignalBlocker blocker(tree_);
            qDeleteAll(item->takeChildren());
            item->setExpanded(false);
        }
        item->setData(0, LoadedRole, false);
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        const QString id = item->data(0, ProfileRole).toString();
        const auto pIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
        if (pIt != profiles_.cend())
            updateConnectionTooltip(*pIt);
        const QString detail = reason.trimmed().isEmpty()
            ? quesail::trText(QStringLiteral("连接失败"))
            : reason.trimmed();
        const QString tip = item->toolTip(0);
        const QString notice = quesail::trText(QStringLiteral("上次启动自动连接失败：%1（右键刷新或双击可重试）")).arg(detail);
        item->setToolTip(0, tip.isEmpty() ? notice : (tip + QLatin1Char('\n') + notice));
    }
    if (startupAutoConnect_) {
        const QString label = profileName.trimmed().isEmpty() ? QStringLiteral("?") : profileName.trimmed();
        if (!startupAutoConnect_->failedNames.contains(label))
            startupAutoConnect_->failedNames.append(label);
        lastStartupAutoConnectFailureCount_ = int(startupAutoConnect_->failedNames.size());
        if (lastStartupAutoConnectFailureCount_ == 1) {
            emit statusChanged(quesail::trText(QStringLiteral("启动自动连接未就绪：%1（悬停节点查看原因，右键可重试）"))
                                   .arg(startupAutoConnect_->failedNames.first()));
        } else {
            emit statusChanged(quesail::trText(QStringLiteral("%1 个启动自动连接未就绪（悬停节点查看原因，右键可重试）"))
                                   .arg(lastStartupAutoConnectFailureCount_));
        }
    }
    updateTreePresentation();
}

void NavigationPane::advanceStartupAutoConnect() {
    if (!startupAutoConnect_ || !tree_)
        return;
    if (!startupAutoConnect_->waitingProfileId.isEmpty())
        return;
    if (dialogOpen_ || menuOpen_ || navigationRestoreActive() ||
        service_.operationBusy() || service_.catalogBusy() || !refreshRequest_.isEmpty()) {
        scheduleStartupAutoConnect(250);
        return;
    }

    while (!startupAutoConnect_->queue.isEmpty()) {
        const QString id = startupAutoConnect_->queue.takeFirst();
        auto pIt = std::find_if(profiles_.begin(), profiles_.end(),
                                [&](const auto &p) { return p.id == id; });
        QTreeWidgetItem *item = connectionItem(id);
        if (pIt == profiles_.end() || !item || connectionOpen(id) || item->data(0, LoadedRole).toBool())
            continue;
        if (!isAutoRestorableProfile(*pIt))
            continue;

        const auto missing = quesail::checkMissingDriverForConnection(*pIt);
        if (missing.reason != quesail::MissingDriverReason::None) {
            recordStartupAutoConnectFailure(item, pIt->name, missing.message);
            continue;
        }

        const bool hasSavedCreds =
            pIt->driver == quesail::DatabaseKind::SQLite ||
            pIt->savePassword ||
            pIt->credentialSource == quesail::CredentialSource::Passwordless ||
            quesail::usesExternalDatabaseAuth(*pIt);
        const bool needsSshPrompt =
            pIt->ssh.enabled && !pIt->ssh.savePassword &&
            (pIt->ssh.authentication == quesail::SshAuthentication::Password ||
             pIt->ssh.authentication == quesail::SshAuthentication::PasswordAndKey);
        if (!hasSavedCreds || needsSshPrompt || !silentCredentialLoader_ || !silentCredentialLoader_(*pIt)) {
            recordStartupAutoConnectFailure(item, pIt->name, quesail::trText(QStringLiteral("需要手动输入凭据")));
            continue;
        }

        auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        node.tableProperties[QStringLiteral("catalogObjectLimit")] = effectiveCatalogLimit(id, node);
        const QString request = item->data(0, RequestRole).toString();
        startupAutoConnect_->waitingProfileId = id;
        if (service_.catalog(*pIt, node, request, false)) {
            catalogRequest_ = request;
            emit catalogActivityChanged();
            return;
        }
        startupAutoConnect_->waitingProfileId.clear();
        startupAutoConnect_->queue.prepend(id);
        scheduleStartupAutoConnect(250);
        return;
    }

    lastStartupAutoConnectFailureCount_ = int(startupAutoConnect_->failedNames.size());
    startupAutoConnect_.reset();
}

void NavigationPane::onStartupAutoConnectLoaded(QTreeWidgetItem *item) {
    if (!startupAutoConnect_)
        return;
    startupAutoConnect_->waitingProfileId.clear();
    if (item && tree_) {
        {
            const QSignalBlocker blocker(tree_);
            item->setExpanded(true);
        }
        const QString id = item->data(0, ProfileRole).toString();
        const auto pIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &p) { return p.id == id; });
        if (pIt != profiles_.cend())
            updateConnectionTooltip(*pIt);
    }
    scheduleStartupAutoConnect(0);
}

void NavigationPane::handleStartupAutoConnectFailure(QTreeWidgetItem *item, const QString &errorDetail) {
    if (!startupAutoConnect_)
        return;
    startupAutoConnect_->waitingProfileId.clear();
    if (!errorDetail.trimmed().isEmpty()) {
        QString profileName;
        if (item) {
            const QString id = item->data(0, ProfileRole).toString();
            const auto pIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                          [&](const auto &p) { return p.id == id; });
            profileName = pIt != profiles_.cend() ? pIt->name : item->text(0);
        }
        recordStartupAutoConnectFailure(item, profileName, errorDetail);
    } else if (item && tree_) {
        const QSignalBlocker blocker(tree_);
        qDeleteAll(item->takeChildren());
        item->setExpanded(false);
        item->setData(0, LoadedRole, false);
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        updateTreePresentation();
    }
    scheduleStartupAutoConnect(0);
}

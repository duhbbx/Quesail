// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "saved_sql_target_store.hpp"

#include "quesail/local_store.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <algorithm>

namespace {

constexpr const char *kStoreKey = "saved-sql-targets";
constexpr int kMaxTargets = 500;

QString canonicalTargetKey(const QString &filePath) {
    if (filePath.trimmed().isEmpty())
        return {};
    const QFileInfo info(filePath);
    const QString canonical = info.canonicalFilePath();
    return QDir::cleanPath(canonical.isEmpty() ? info.absoluteFilePath() : canonical);
}

struct StoredTarget {
    QString path;
    QString profileId;
    QString database;
    QString schema;
    qint64 updatedAt = 0;
};

QVector<StoredTarget> loadTargets(const QString &storePath) {
    QVector<StoredTarget> items;
    const auto bytes = quesail::localDocument(storePath, QString::fromLatin1(kStoreKey));
    if (!bytes)
        return items;
    const QJsonDocument doc = QJsonDocument::fromJson(*bytes);
    const QJsonArray arr = doc.object().value(QStringLiteral("targets")).toArray();
    items.reserve(int(arr.size()));
    for (const QJsonValue &val : arr) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        StoredTarget t;
        t.path = obj.value(QStringLiteral("path")).toString();
        t.profileId = obj.value(QStringLiteral("profileId")).toString();
        t.database = obj.value(QStringLiteral("database")).toString();
        t.schema = obj.value(QStringLiteral("schema")).toString();
        t.updatedAt = qint64(obj.value(QStringLiteral("updatedAt")).toDouble(0));
        if (!t.path.isEmpty() && !t.profileId.isEmpty())
            items.append(t);
    }
    return items;
}

void saveTargets(const QString &storePath, const QVector<StoredTarget> &items) {
    QJsonArray arr;
    for (const StoredTarget &t : items) {
        QJsonObject obj;
        obj.insert(QStringLiteral("path"), t.path);
        obj.insert(QStringLiteral("profileId"), t.profileId);
        obj.insert(QStringLiteral("database"), t.database);
        obj.insert(QStringLiteral("schema"), t.schema);
        obj.insert(QStringLiteral("updatedAt"), double(t.updatedAt));
        arr.append(obj);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("targets"), arr);
    quesail::LocalStore store(storePath);
    store.putDocument(QString::fromLatin1(kStoreKey), QJsonDocument(root).toJson(QJsonDocument::Compact));
}

struct PaneSaveHookEntry {
    std::function<void(const QString &)> beforeSave;
    std::function<void(const QString &)> afterSave;
};

QHash<QObject *, PaneSaveHookEntry> &saveHooks() {
    static QHash<QObject *, PaneSaveHookEntry> hooks;
    return hooks;
}

} // namespace

void recordSavedSqlTarget(const QString &dataDirectory,
                          const QString &filePath,
                          const SavedSqlTarget &target) {
    if (dataDirectory.trimmed().isEmpty() || target.profileId.trimmed().isEmpty())
        return;
    const QString key = canonicalTargetKey(filePath);
    if (key.isEmpty())
        return;
    try {
        const QString storePath = quesail::localStorePath(dataDirectory);
        QVector<StoredTarget> items = loadTargets(storePath);
        items.erase(std::remove_if(items.begin(), items.end(), [&](const StoredTarget &t) {
                        return t.path == key;
                    }),
                    items.end());
        StoredTarget next;
        next.path = key;
        next.profileId = target.profileId;
        next.database = target.database;
        next.schema = target.schema;
        next.updatedAt = QDateTime::currentMSecsSinceEpoch();
        items.prepend(next);
        while (int(items.size()) > kMaxTargets)
            items.removeLast();
        saveTargets(storePath, items);
    } catch (...) {
        // Non-fatal metadata record failure should never block saving a SQL file.
    }
}

std::optional<SavedSqlTarget> lookupSavedSqlTarget(const QString &dataDirectory,
                                                   const QString &filePath) {
    if (dataDirectory.trimmed().isEmpty())
        return std::nullopt;
    const QString key = canonicalTargetKey(filePath);
    if (key.isEmpty())
        return std::nullopt;
    try {
        const QString storePath = quesail::localStorePath(dataDirectory);
        const QVector<StoredTarget> items = loadTargets(storePath);
        for (const StoredTarget &t : items) {
            if (t.path == key)
                return SavedSqlTarget{t.profileId, t.database, t.schema};
        }
    } catch (...) {
        return std::nullopt;
    }
    return std::nullopt;
}

void registerQueryPaneSaveHooks(QObject *pane,
                                std::function<void(const QString &targetPath)> beforeSave,
                                std::function<void(const QString &savedPath)> afterSave) {
    if (!pane)
        return;
    const bool inserted = !saveHooks().contains(pane);
    saveHooks()[pane] = PaneSaveHookEntry{std::move(beforeSave), std::move(afterSave)};
    if (inserted) {
        QObject::connect(pane, &QObject::destroyed, pane, [pane] {
            saveHooks().remove(pane);
        });
    }
}

void notifyQueryPaneBeforeSave(QObject *pane, const QString &targetPath) {
    const auto it = saveHooks().constFind(pane);
    if (it != saveHooks().constEnd() && it.value().beforeSave)
        it.value().beforeSave(targetPath);
}

void notifyQueryPaneAfterSave(QObject *pane, const QString &savedPath) {
    const auto it = saveHooks().constFind(pane);
    if (it != saveHooks().constEnd() && it.value().afterSave)
        it.value().afterSave(savedPath);
}

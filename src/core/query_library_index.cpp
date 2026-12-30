// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/query_library_index.hpp"

#include "quesail/local_store.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr const char *kIndexDocumentKey = "query-library-index";

[[noreturn]] void failIndex(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QString utcNowIso() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QString normalizeRelPath(const QString &raw) {
    QString clean = QDir::fromNativeSeparators(raw.trimmed());
    while (clean.startsWith(QStringLiteral("./")))
        clean = clean.mid(2);
    return clean;
}

bool isSafeRelativePath(const QString &rel) {
    if (rel.isEmpty() || QDir::isAbsolutePath(rel) || rel.contains(QChar::Null) ||
        rel.contains(QLatin1Char('\\')))
        return false;
    const QStringList parts = rel.split(QLatin1Char('/'));
    for (const QString &part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral(".."))
            return false;
    }
    return true;
}

QString stripSqlSuffix(QString name) {
    name = name.trimmed();
    if (name.endsWith(QStringLiteral(".sql"), Qt::CaseInsensitive))
        name.chop(4);
    return name;
}

QString scopeHashKey(const QString &profileId, const QString &database, const QString &schema) {
    const QByteArray scopeJson =
        QJsonDocument(QJsonArray{profileId, database, schema}).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(scopeJson, QCryptographicHash::Sha256).toHex());
}

QString legacyGroupLookupKey(const QString &profileId, const QString &database,
                             const QString &schema, const QString &fileName) {
    return profileId + QChar(0x1f) + database + QChar(0x1f) + schema + QChar(0x1f) +
           fileName.toLower();
}

void validateIndex(const QueryLibraryIndex &index) {
    if (int(index.entries.size()) > 20000)
        failIndex(QStringLiteral("查询库索引超过数量上限"));
    QSet<QString> ids;
    QSet<QString> relPaths;
    for (const auto &entry : index.entries) {
        if (entry.id.isEmpty() || ids.contains(entry.id))
            failIndex(QStringLiteral("查询库索引 ID 无效或重复"));
        if (entry.name.trimmed().isEmpty())
            failIndex(QStringLiteral("查询名称不能为空"));
        const QString rel = normalizeRelPath(entry.relativePath);
        if (!isSafeRelativePath(rel) || relPaths.contains(rel))
            failIndex(QStringLiteral("查询库文件路径无效或重复"));
        ids.insert(entry.id);
        relPaths.insert(rel);
    }
}

QueryLibraryIndex decodeIndex(const std::optional<QByteArray> &bytes) {
    QueryLibraryIndex index;
    if (!bytes || bytes->isEmpty())
        return index;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(*bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return index;
    const QJsonObject root = doc.object();
    const QJsonArray arr = root.value(QStringLiteral("entries")).toArray();
    index.entries.reserve(int(arr.size()));
    for (const QJsonValue &val : arr) {
        if (!val.isObject())
            continue;
        const QJsonObject o = val.toObject();
        QueryLibraryEntry e;
        e.id = o.value(QStringLiteral("id")).toString();
        e.name = o.value(QStringLiteral("name")).toString();
        e.relativePath = normalizeRelPath(o.value(QStringLiteral("relativePath")).toString());
        e.profileId = o.value(QStringLiteral("profileId")).toString();
        e.database = o.value(QStringLiteral("database")).toString();
        e.schema = o.value(QStringLiteral("schema")).toString();
        e.groupId = o.value(QStringLiteral("groupId")).toString();
        e.createdAt = o.value(QStringLiteral("createdAt")).toString();
        e.updatedAt = o.value(QStringLiteral("updatedAt")).toString();
        if (!e.id.isEmpty() && !e.name.isEmpty() && isSafeRelativePath(e.relativePath))
            index.entries.append(e);
    }
    return index;
}

QByteArray encodeIndex(const QueryLibraryIndex &index) {
    QJsonArray arr;
    for (const auto &e : index.entries) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), e.id);
        o.insert(QStringLiteral("name"), e.name);
        o.insert(QStringLiteral("relativePath"), normalizeRelPath(e.relativePath));
        o.insert(QStringLiteral("profileId"), e.profileId);
        o.insert(QStringLiteral("database"), e.database);
        o.insert(QStringLiteral("schema"), e.schema);
        o.insert(QStringLiteral("groupId"), e.groupId);
        o.insert(QStringLiteral("createdAt"), e.createdAt);
        o.insert(QStringLiteral("updatedAt"), e.updatedAt);
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("entries"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QString newEntryId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

} // namespace

const QueryLibraryEntry *QueryLibraryIndex::findById(const QString &id) const {
    for (int i = 0; i < int(entries.size()); ++i) {
        if (entries.at(i).id == id)
            return &entries.at(i);
    }
    return nullptr;
}

const QueryLibraryEntry *QueryLibraryIndex::findByRelativePath(const QString &relPath) const {
    const QString norm = normalizeRelPath(relPath);
    for (int i = 0; i < int(entries.size()); ++i) {
        if (normalizeRelPath(entries.at(i).relativePath) == norm)
            return &entries.at(i);
    }
    return nullptr;
}

const QueryLibraryEntry *QueryLibraryIndex::findByScopeAndName(const QString &profileId,
                                                               const QString &database,
                                                               const QString &schema,
                                                               const QString &name) const {
    const QString target = stripSqlSuffix(name);
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        if (e.profileId == profileId && e.database == database && e.schema == schema &&
            QString::compare(e.name, target, Qt::CaseInsensitive) == 0) {
            return &e;
        }
    }
    return nullptr;
}

QString queryLibraryFilesDirectory(const QString &workspace) {
    return QDir(workspace).filePath(QStringLiteral("queries/files"));
}

QString resolveQueryLibraryFilePath(const QString &workspace, const QString &relativePath) {
    const QString rel = normalizeRelPath(relativePath);
    if (workspace.trimmed().isEmpty() || !isSafeRelativePath(rel))
        return {};
    const QDir queriesRoot(QDir(workspace).filePath(QStringLiteral("queries")));
    return QDir::cleanPath(queriesRoot.filePath(rel));
}

QString allocateQueryLibraryFilePath(const QString &workspace, const QString &desiredFileName) {
    QString base = desiredFileName.trimmed();
    if (base.endsWith(QStringLiteral(".sql"), Qt::CaseInsensitive))
        base.chop(4);
    if (base.isEmpty())
        base = QStringLiteral("query");
    const QDir filesDir(queryLibraryFilesDirectory(workspace));
    filesDir.mkpath(QStringLiteral("."));
    QString candidate = base + QStringLiteral(".sql");
    if (!QFileInfo::exists(filesDir.filePath(candidate)))
        return QStringLiteral("files/") + candidate;
    for (int suffix = 2; suffix < 10000; ++suffix) {
        candidate = QStringLiteral("%1-%2.sql").arg(base).arg(suffix);
        if (!QFileInfo::exists(filesDir.filePath(candidate)))
            return QStringLiteral("files/") + candidate;
    }
    return QStringLiteral("files/%1-%2.sql").arg(base, newEntryId().left(8));
}

QueryLibraryIndex loadQueryLibraryIndex(const QString &storePath) {
    if (storePath.trimmed().isEmpty() || !QFileInfo::exists(storePath))
        return {};
    return decodeIndex(LocalStore(storePath).document(QLatin1String(kIndexDocumentKey)));
}

void updateQueryLibraryIndex(const QString &storePath,
                             const std::function<void(QueryLibraryIndex &)> &change) {
    LocalStore store(storePath);
    store.transaction([&] {
        QueryLibraryIndex index = decodeIndex(store.document(QLatin1String(kIndexDocumentKey)));
        change(index);
        validateIndex(index);
        store.putDocument(QLatin1String(kIndexDocumentKey), encodeIndex(index));
    });
}

QueryLibraryIndex syncQueryLibraryIndex(const QString &workspace,
                                        const QString &storePath,
                                        const QVector<QueryLibraryScope> &knownScopes,
                                        const QVector<QueryFileGroup> &legacyFileGroups) {
    QueryLibraryIndex index = loadQueryLibraryIndex(storePath);
    if (workspace.trimmed().isEmpty())
        return index;

    bool changed = false;

    // 1. Prune entries whose underlying file no longer exists (or turned into a symlink).
    const int beforePrune = int(index.entries.size());
    index.entries.erase(
        std::remove_if(index.entries.begin(), index.entries.end(),
                       [&](const QueryLibraryEntry &e) {
                           const QString abs = resolveQueryLibraryFilePath(workspace, e.relativePath);
                           const QFileInfo fi(abs);
                           return abs.isEmpty() || !fi.isFile() || fi.isSymLink();
                       }),
        index.entries.end());
    if (int(index.entries.size()) != beforePrune)
        changed = true;

    // 2. Build reverse hash -> scope map and legacy file group map.
    QHash<QString, QueryLibraryScope> hashToScope;
    for (const auto &scope : knownScopes) {
        if (!scope.profileId.isEmpty())
            hashToScope.insert(scopeHashKey(scope.profileId, scope.database, scope.schema), scope);
    }
    QHash<QString, QString> legacyGroups;
    for (const auto &fg : legacyFileGroups) {
        if (!fg.profileId.isEmpty()) {
            const QString hk = scopeHashKey(fg.profileId, fg.database, fg.schema);
            if (!hashToScope.contains(hk))
                hashToScope.insert(hk, QueryLibraryScope{fg.profileId, fg.database, fg.schema});
            legacyGroups.insert(legacyGroupLookupKey(fg.profileId, fg.database, fg.schema, fg.fileName),
                                fg.groupId);
        }
    }

    QHash<QString, int> rowByRel;
    for (int i = 0; i < int(index.entries.size()); ++i)
        rowByRel.insert(normalizeRelPath(index.entries.at(i).relativePath), i);

    const QString now = utcNowIso();
    const QDir queriesRoot(QDir(workspace).filePath(QStringLiteral("queries")));
    if (queriesRoot.exists()) {
        // 3. Scan "queries/files/" directory (human-readable storage).
        const QDir filesDir(queriesRoot.filePath(QStringLiteral("files")));
        if (filesDir.exists()) {
            for (const QFileInfo &fi : filesDir.entryInfoList(QStringList{QStringLiteral("*.sql")},
                                                              QDir::Files | QDir::NoSymLinks,
                                                              QDir::Name | QDir::IgnoreCase)) {
                const QString rel = QStringLiteral("files/") + fi.fileName();
                if (rowByRel.contains(rel)) {
                    const int idx = rowByRel.value(rel);
                    auto &entry = index.entries[idx];
                    if (entry.groupId.isEmpty() && !entry.profileId.isEmpty()) {
                        const QString gid = legacyGroups.value(
                            legacyGroupLookupKey(entry.profileId, entry.database, entry.schema, fi.fileName()));
                        if (!gid.isEmpty()) {
                            entry.groupId = gid;
                            entry.updatedAt = now;
                            changed = true;
                        }
                    }
                    continue;
                }
                QueryLibraryEntry next;
                next.id = newEntryId();
                next.name = fi.completeBaseName();
                next.relativePath = rel;
                next.createdAt = now;
                next.updatedAt = now;
                rowByRel.insert(rel, int(index.entries.size()));
                index.entries.append(next);
                changed = true;
            }
        }

        // 4. Scan legacy/orphan subdirectories under "queries/<dir>/" (skip "files" and dot-dirs).
        for (const QFileInfo &dirInfo : queriesRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                                                                  QDir::Name | QDir::IgnoreCase)) {
            const QString dirName = dirInfo.fileName();
            if (dirName.isEmpty() || dirName == QStringLiteral("files") || dirName.startsWith(QLatin1Char('.')))
                continue;
            const QDir subDir(dirInfo.absoluteFilePath());
            for (const QFileInfo &fi : subDir.entryInfoList(QStringList{QStringLiteral("*.sql")},
                                                            QDir::Files | QDir::NoSymLinks,
                                                            QDir::Name | QDir::IgnoreCase)) {
                const QString rel = dirName + QLatin1Char('/') + fi.fileName();
                if (rowByRel.contains(rel)) {
                    // Existing entry keeps its user-rebound scope! Backfill missing scope/groupId only if empty.
                    const int idx = rowByRel.value(rel);
                    auto &entry = index.entries[idx];
                    if (entry.profileId.isEmpty() && hashToScope.contains(dirName)) {
                        const auto sc = hashToScope.value(dirName);
                        entry.profileId = sc.profileId;
                        entry.database = sc.database;
                        entry.schema = sc.schema;
                        entry.updatedAt = now;
                        changed = true;
                    }
                    if (entry.groupId.isEmpty() && !entry.profileId.isEmpty()) {
                        const QString gid = legacyGroups.value(
                            legacyGroupLookupKey(entry.profileId, entry.database, entry.schema, fi.fileName()));
                        if (!gid.isEmpty()) {
                            entry.groupId = gid;
                            entry.updatedAt = now;
                            changed = true;
                        }
                    }
                    continue;
                }
                QueryLibraryEntry next;
                next.id = newEntryId();
                next.name = fi.completeBaseName();
                next.relativePath = rel;
                if (hashToScope.contains(dirName)) {
                    const auto sc = hashToScope.value(dirName);
                    next.profileId = sc.profileId;
                    next.database = sc.database;
                    next.schema = sc.schema;
                    next.groupId = legacyGroups.value(
                        legacyGroupLookupKey(sc.profileId, sc.database, sc.schema, fi.fileName()));
                }
                next.createdAt = now;
                next.updatedAt = now;
                rowByRel.insert(rel, int(index.entries.size()));
                index.entries.append(next);
                changed = true;
            }
        }
    }

    if (changed && !storePath.trimmed().isEmpty()) {
        LocalStore store(storePath);
        store.transaction([&] {
            validateIndex(index);
            store.putDocument(QLatin1String(kIndexDocumentKey), encodeIndex(index));
        });
    }
    return index;
}

QueryLibraryEntry registerQueryLibraryFile(const QString &workspace,
                                           const QString &storePath,
                                           const QString &name,
                                           const QString &relativePath,
                                           const QueryLibraryScope &scope,
                                           const QString &groupId) {
    Q_UNUSED(workspace);
    const QString normRel = normalizeRelPath(relativePath);
    const QString displayName = stripSqlSuffix(name);
    const QString now = utcNowIso();
    QueryLibraryEntry result;
    updateQueryLibraryIndex(storePath, [&](QueryLibraryIndex &index) {
        for (int i = 0; i < int(index.entries.size()); ++i) {
            if (normalizeRelPath(index.entries.at(i).relativePath) == normRel) {
                auto &existing = index.entries[i];
                existing.name = displayName;
                existing.profileId = scope.profileId;
                existing.database = scope.database;
                existing.schema = scope.schema;
                if (!groupId.isNull())
                    existing.groupId = groupId;
                existing.updatedAt = now;
                result = existing;
                return;
            }
        }
        QueryLibraryEntry next;
        next.id = newEntryId();
        next.name = displayName;
        next.relativePath = normRel;
        next.profileId = scope.profileId;
        next.database = scope.database;
        next.schema = scope.schema;
        next.groupId = groupId;
        next.createdAt = now;
        next.updatedAt = now;
        index.entries.append(next);
        result = next;
    });
    return result;
}

QVector<QueryLibraryEntry> listIndexedQueriesForScope(const QString &workspace,
                                                      const QString &storePath,
                                                      const QueryLibraryScope &scope,
                                                      const QVector<QueryFileGroup> &legacyFileGroups) {
    const QueryLibraryIndex index = syncQueryLibraryIndex(workspace, storePath, {scope}, legacyFileGroups);
    QVector<QueryLibraryEntry> out;
    for (const auto &entry : index.entries) {
        if (entry.profileId == scope.profileId && entry.database == scope.database &&
            entry.schema == scope.schema) {
            out.append(entry);
        }
    }
    std::sort(out.begin(), out.end(), [](const QueryLibraryEntry &a, const QueryLibraryEntry &b) {
        return QString::compare(a.name, b.name, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QString findSavedQueryFilePath(const QString &workspace,
                               const QString &storePath,
                               const QString &profileId,
                               const QString &database,
                               const QString &schema,
                               const QString &nameOrFileName) {
    const QueryLibraryScope scope{profileId, database, schema};
    const QueryLibraryIndex index = syncQueryLibraryIndex(workspace, storePath, {scope}, {});
    if (const auto *entry = index.findByScopeAndName(profileId, database, schema, nameOrFileName)) {
        const QString abs = resolveQueryLibraryFilePath(workspace, entry->relativePath);
        if (!abs.isEmpty() && QFileInfo(abs).isFile() && !QFileInfo(abs).isSymLink())
            return abs;
    }
    // Fallback to legacy directory path.
    const QString fileName = nameOrFileName.endsWith(QStringLiteral(".sql"), Qt::CaseInsensitive)
                                 ? nameOrFileName
                                 : (nameOrFileName + QStringLiteral(".sql"));
    const QDir legacyDir(queryLibraryDirectory(workspace, profileId, database, schema));
    const QString legacyPath = legacyDir.filePath(fileName);
    const QFileInfo fi(legacyPath);
    if (fi.isFile() && !fi.isSymLink())
        return legacyPath;
    return {};
}

} // namespace quesail

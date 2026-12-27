// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_bookmarks.hpp"

#include "quesail/local_store.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace quesail::ui {
namespace {

const QString kBookmarksKey = QStringLiteral("object-storage-bookmarks");
const QString kLastPathKey = QStringLiteral("object-storage-last-path");

QJsonArray readJsonArray(const QString &dataDirectory, const QString &key) {
    if (dataDirectory.isEmpty()) return {};
    try {
        const quesail::LocalStore store(quesail::localStorePath(dataDirectory));
        if (const auto bytes = store.document(key)) {
            const auto doc = QJsonDocument::fromJson(*bytes);
            if (doc.isArray()) return doc.array();
        }
    } catch (...) {}
    return {};
}

QJsonObject readJsonObject(const QString &dataDirectory, const QString &key) {
    if (dataDirectory.isEmpty()) return {};
    try {
        const quesail::LocalStore store(quesail::localStorePath(dataDirectory));
        if (const auto bytes = store.document(key)) {
            const auto doc = QJsonDocument::fromJson(*bytes);
            if (doc.isObject()) return doc.object();
        }
    } catch (...) {}
    return {};
}

} // namespace

ObjectStorageBookmarkStore::ObjectStorageBookmarkStore(const QString &dataDirectory)
    : dataDirectory_(dataDirectory) {}

QVector<ObjectStorageBookmark> ObjectStorageBookmarkStore::bookmarks(const QString &profileId) const {
    QVector<ObjectStorageBookmark> out;
    const QJsonArray arr = readJsonArray(dataDirectory_, kBookmarksKey);
    for (const auto &v : arr) {
        const auto o = v.toObject();
        const QString pid = o.value(QStringLiteral("profileId")).toString();
        if (!profileId.isEmpty() && pid != profileId) continue;
        ObjectStorageBookmark bm;
        bm.profileId = pid;
        bm.bucket = o.value(QStringLiteral("bucket")).toString();
        bm.prefix = o.value(QStringLiteral("prefix")).toString();
        bm.label = o.value(QStringLiteral("label")).toString();
        if (!bm.bucket.isEmpty()) out.append(bm);
    }
    return out;
}

void ObjectStorageBookmarkStore::addBookmark(const ObjectStorageBookmark &bm) {
    if (dataDirectory_.isEmpty() || bm.bucket.trimmed().isEmpty()) return;
    QJsonArray arr = readJsonArray(dataDirectory_, kBookmarksKey);
    const QString normPfx = quesail::normalizeObjectStoragePrefix(bm.prefix);
    for (int i = int(arr.size()) - 1; i >= 0; --i) {
        const auto o = arr.at(i).toObject();
        if (o.value(QStringLiteral("profileId")).toString() == bm.profileId &&
            o.value(QStringLiteral("bucket")).toString() == bm.bucket &&
            o.value(QStringLiteral("prefix")).toString() == normPfx) {
            arr.removeAt(i);
        }
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("profileId"), bm.profileId);
    obj.insert(QStringLiteral("bucket"), bm.bucket);
    obj.insert(QStringLiteral("prefix"), normPfx);
    obj.insert(QStringLiteral("label"), bm.label.trimmed().isEmpty()
                                            ? (bm.bucket + QLatin1Char('/') + normPfx)
                                            : bm.label.trimmed());
    arr.append(obj);
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        store.putDocument(kBookmarksKey, QJsonDocument(arr).toJson(QJsonDocument::Compact));
    } catch (...) {}
}

void ObjectStorageBookmarkStore::removeBookmark(const QString &profileId,
                                                const QString &bucket,
                                                const QString &prefix) {
    if (dataDirectory_.isEmpty()) return;
    const QString normPfx = quesail::normalizeObjectStoragePrefix(prefix);
    QJsonArray arr = readJsonArray(dataDirectory_, kBookmarksKey);
    QJsonArray kept;
    for (const auto &v : arr) {
        const auto o = v.toObject();
        if (o.value(QStringLiteral("profileId")).toString() == profileId &&
            o.value(QStringLiteral("bucket")).toString() == bucket &&
            o.value(QStringLiteral("prefix")).toString() == normPfx)
            continue;
        kept.append(v);
    }
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        store.putDocument(kBookmarksKey, QJsonDocument(kept).toJson(QJsonDocument::Compact));
    } catch (...) {}
}

void ObjectStorageBookmarkStore::saveLastPath(const QString &profileId,
                                              const QString &bucket,
                                              const QString &prefix) {
    if (dataDirectory_.isEmpty() || profileId.isEmpty() || bucket.isEmpty()) return;
    QJsonObject obj = readJsonObject(dataDirectory_, kLastPathKey);
    QJsonObject entry;
    entry.insert(QStringLiteral("bucket"), bucket);
    entry.insert(QStringLiteral("prefix"), quesail::normalizeObjectStoragePrefix(prefix));
    obj.insert(profileId, entry);
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        store.putDocument(kLastPathKey, QJsonDocument(obj).toJson(QJsonDocument::Compact));
    } catch (...) {}
}

bool ObjectStorageBookmarkStore::loadLastPath(const QString &profileId,
                                              QString *bucketOut,
                                              QString *prefixOut) const {
    if (dataDirectory_.isEmpty() || profileId.isEmpty()) return false;
    const QJsonObject obj = readJsonObject(dataDirectory_, kLastPathKey);
    if (!obj.contains(profileId)) return false;
    const auto entry = obj.value(profileId).toObject();
    const QString b = entry.value(QStringLiteral("bucket")).toString();
    if (b.isEmpty()) return false;
    if (bucketOut) *bucketOut = b;
    if (prefixOut) *prefixOut = entry.value(QStringLiteral("prefix")).toString();
    return true;
}

QNetworkRequest makeObjectStorageWebDavRequest(const quesail::ObjectStorageProfile &profile,
                                               const QString &bucket,
                                               const QString &keyOrPrefix,
                                               const QByteArray &depth) {
    QString path = bucket.trimmed();
    if (!keyOrPrefix.trimmed().isEmpty()) {
        if (!path.isEmpty() && !path.endsWith('/')) path += QLatin1Char('/');
        path += keyOrPrefix;
    }
    QNetworkRequest req(quesail::buildWebDavUrl(profile, path));
    req.setTransferTimeout(30000);
    const QByteArray auth = quesail::webDavAuthHeader(profile);
    if (!auth.isEmpty()) req.setRawHeader("Authorization", auth);
    if (!depth.isEmpty()) req.setRawHeader("Depth", depth);
    return req;
}

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_storage.hpp"

#include <QNetworkRequest>
#include <QString>
#include <QVector>

namespace quesail::ui {

struct ObjectStorageBookmark {
    QString profileId;
    QString bucket;
    QString prefix;
    QString label;
};

class ObjectStorageBookmarkStore {
public:
    explicit ObjectStorageBookmarkStore(const QString &dataDirectory);

    QVector<ObjectStorageBookmark> bookmarks(const QString &profileId) const;
    void addBookmark(const ObjectStorageBookmark &bm);
    void removeBookmark(const QString &profileId, const QString &bucket, const QString &prefix);

    void saveLastPath(const QString &profileId, const QString &bucket, const QString &prefix);
    bool loadLastPath(const QString &profileId, QString *bucketOut, QString *prefixOut) const;

private:
    QString dataDirectory_;
};

// Shared WebDAV request helper (#8) to keep object_storage_pane.cpp compact.
QNetworkRequest makeObjectStorageWebDavRequest(const quesail::ObjectStorageProfile &profile,
                                               const QString &bucket,
                                               const QString &keyOrPrefix = {},
                                               const QByteArray &depth = {});

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_storage.hpp"

#include <QObject>
#include <QSortFilterProxyModel>
#include <QVector>
#include <functional>

class QMenu;
class QNetworkAccessManager;
class QTreeView;
class QWidget;

namespace quesail::ui {

class ObjectStorageTransferManager;

constexpr int kObjEntryIndexRole = Qt::UserRole + 1;
constexpr int kObjIsFolderRole = Qt::UserRole + 2;
constexpr int kObjNumericSizeRole = Qt::UserRole + 3;

class ObjectSortProxyModel final : public QSortFilterProxyModel {
public:
    explicit ObjectSortProxyModel(QObject *parent = nullptr);
    void setKindFilter(int mode);
    void setQueryText(const QString &q);

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

private:
    int kindMode_ = 0;
    QString query_;
};

struct ObjectStorageExtCallbacks {
    std::function<quesail::ObjectStorageProfile()> profile;
    std::function<QString()> bucket;
    std::function<QString()> prefix;
    std::function<QVector<quesail::ObjectStorageProfile>()> savedProfiles;
    std::function<QStringList()> selectedFileKeys;
    std::function<ObjectStorageTransferManager *()> transferManager;
    std::function<QString()> dataDirectory;
    std::function<void(const QString &bucket, const QString &key)> locateObject;
    std::function<void(const QString &bucket, const QString &prefix)> navigateTo;
    std::function<void()> refreshCurrent;
    std::function<void()> showTransfers;
    std::function<void()> onOpenOrInspect;
    std::function<void()> onParentFolder;
    std::function<void()> onToggleInspector;
    std::function<void()> onDeleteSelected;
};

void installObjectStorageKeyboardFilter(QTreeView *view,
                                        const ObjectStorageExtCallbacks &callbacks);

void openObjectStorageToolsMenu(QWidget *parent,
                                const QPoint &globalPos,
                                const ObjectStorageExtCallbacks &callbacks);

void startWebDavListRequest(QNetworkAccessManager *network,
                            const quesail::ObjectStorageProfile &profile,
                            const QString &bucket,
                            const QString &prefix,
                            QObject *context,
                            std::function<void(const QVector<quesail::ObjectStorageEntry> &entries, const QString &error)> done);

void startWebDavMkcolRequest(QNetworkAccessManager *network,
                             const quesail::ObjectStorageProfile &profile,
                             const QString &bucket,
                             const QString &folderKey,
                             QObject *context,
                             std::function<void(bool ok, const QString &error)> done);

void startWebDavDeleteRequest(QNetworkAccessManager *network,
                              const quesail::ObjectStorageProfile &profile,
                              const QString &bucket,
                              const QString &key,
                              QObject *context,
                              std::function<void(bool ok, const QString &error)> done);

} // namespace quesail::ui

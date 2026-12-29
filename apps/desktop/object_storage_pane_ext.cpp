// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_pane_ext.hpp"
#include "../src/drivers/data_files_catalog.hpp"
#include <QApplication>
#include <QClipboard>

#include "object_storage_bookmarks.hpp"
#include "object_storage_sync_dialog.hpp"
#include "object_storage_tools_dialogs.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QBuffer>
#include <QEvent>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSslError>
#include <QTreeView>

namespace quesail::ui {
namespace {

class FinderKeyFilter final : public QObject {
public:
    FinderKeyFilter(QObject *parent, ObjectStorageExtCallbacks cbs)
        : QObject(parent), cbs_(std::move(cbs)) {}

protected:
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() != QEvent::KeyPress) return false;
        auto *ke = static_cast<QKeyEvent *>(event);
        if (ke->modifiers() != Qt::NoModifier) return false;
        switch (ke->key()) {
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if (cbs_.onOpenOrInspect) cbs_.onOpenOrInspect();
            return true;
        case Qt::Key_Backspace:
            if (cbs_.onParentFolder) cbs_.onParentFolder();
            return true;
        case Qt::Key_Space:
            if (cbs_.onToggleInspector) cbs_.onToggleInspector();
            return true;
        case Qt::Key_Delete:
            if (cbs_.onDeleteSelected) cbs_.onDeleteSelected();
            return true;
        default:
            return false;
        }
    }

private:
    ObjectStorageExtCallbacks cbs_;
};

void attachDavSsl(QNetworkReply *reply, bool ignore) {
    if (reply && ignore) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
}

} // namespace

ObjectSortProxyModel::ObjectSortProxyModel(QObject *parent) : QSortFilterProxyModel(parent) {}

void ObjectSortProxyModel::setKindFilter(int mode) {
    if (kindMode_ == mode) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    kindMode_ = mode;
    endFilterChange();
#else
    kindMode_ = mode;
    invalidateFilter();
#endif
}

void ObjectSortProxyModel::setQueryText(const QString &q) {
    const QString trimmed = q.trimmed();
    if (query_ == trimmed) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    query_ = trimmed;
    endFilterChange();
#else
    query_ = trimmed;
    invalidateFilter();
#endif
}

bool ObjectSortProxyModel::filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const {
    const auto *m = sourceModel();
    if (!m) return true;
    const QModelIndex nameIdx = m->index(sourceRow, 0, sourceParent);
    const bool isFolder = nameIdx.data(kObjIsFolderRole).toBool();
    if (kindMode_ == 1 && isFolder) return false;
    if (kindMode_ == 2 && !isFolder) return false;
    if (!query_.isEmpty()) {
        const QString name = nameIdx.data(Qt::DisplayRole).toString();
        const QString storageClass = m->index(sourceRow, 3, sourceParent).data(Qt::DisplayRole).toString();
        if (!name.contains(query_, Qt::CaseInsensitive) &&
            !storageClass.contains(query_, Qt::CaseInsensitive))
            return false;
    }
    return true;
}

bool ObjectSortProxyModel::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    const bool leftFolder = left.siblingAtColumn(0).data(kObjIsFolderRole).toBool();
    const bool rightFolder = right.siblingAtColumn(0).data(kObjIsFolderRole).toBool();
    if (leftFolder != rightFolder)
        return sortOrder() == Qt::AscendingOrder ? leftFolder : rightFolder;
    if (left.column() == 2)
        return left.data(kObjNumericSizeRole).toLongLong() < right.data(kObjNumericSizeRole).toLongLong();
    return QString::localeAwareCompare(left.data(Qt::DisplayRole).toString(),
                                       right.data(Qt::DisplayRole).toString()) < 0;
}

void installObjectStorageKeyboardFilter(QTreeView *view,
                                        const ObjectStorageExtCallbacks &callbacks) {
    if (!view) return;
    view->installEventFilter(new FinderKeyFilter(view, callbacks));
}

void openObjectStorageToolsMenu(QWidget *parent,
                                const QPoint &globalPos,
                                const ObjectStorageExtCallbacks &callbacks) {
    QMenu menu(parent);
    const auto prof = callbacks.profile ? callbacks.profile() : quesail::ObjectStorageProfile{};
    const QString bucket = callbacks.bucket ? callbacks.bucket() : QString{};
    const QString prefix = callbacks.prefix ? callbacks.prefix() : QString{};
    const bool hasBucket = !bucket.isEmpty();

    auto *syncAct = menu.addAction(quesail::trText(QStringLiteral("目录同步与跨云迁移")), parent, [parent, callbacks, prof, bucket, prefix] {
        auto *dlg = new ObjectStorageSyncDialog(prof, bucket, prefix,
                                                callbacks.savedProfiles ? callbacks.savedProfiles() : QVector<quesail::ObjectStorageProfile>{},
                                                callbacks.transferManager ? callbacks.transferManager() : nullptr,
                                                parent);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        QObject::connect(dlg, &ObjectStorageSyncDialog::syncQueued, parent, [callbacks](int) {
            if (callbacks.showTransfers) callbacks.showTransfers();
        });
        dlg->open();
    });
    syncAct->setEnabled(hasBucket && prof.provider != quesail::ObjectStorageProvider::WebDav);

    auto *searchAct = menu.addAction(quesail::trText(QStringLiteral("全局递归搜索")), parent, [parent, callbacks, prof, bucket, prefix] {
        auto *dlg = new ObjectStorageSearchDialog(prof, bucket, prefix, parent);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        QObject::connect(dlg, &ObjectStorageSearchDialog::locateObjectRequested, parent, [callbacks](const QString &b, const QString &k) {
            if (callbacks.locateObject) callbacks.locateObject(b, k);
        });
        dlg->open();
    });
    searchAct->setEnabled(hasBucket && prof.provider != quesail::ObjectStorageProvider::WebDav);

    auto *analyticsAct = menu.addAction(quesail::trText(QStringLiteral("存储空间占用分析")), parent, [parent, callbacks, prof, bucket, prefix] {
        auto *dlg = new ObjectStorageAnalyticsDialog(prof, bucket, prefix, parent);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        QObject::connect(dlg, &ObjectStorageAnalyticsDialog::locateObjectRequested, parent, [callbacks](const QString &b, const QString &k) {
            if (callbacks.locateObject) callbacks.locateObject(b, k);
        });
        dlg->open();
    });
    analyticsAct->setEnabled(hasBucket && prof.provider != quesail::ObjectStorageProvider::WebDav);

    const QStringList selKeys = callbacks.selectedFileKeys ? callbacks.selectedFileKeys() : QStringList{};
    auto *batchAct = menu.addAction(quesail::trText(QStringLiteral("批量运维操作")), parent, [parent, callbacks, prof, bucket, selKeys] {
        auto *dlg = new ObjectStorageBatchOpsDialog(prof, bucket, selKeys, parent);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        QObject::connect(dlg, &ObjectStorageBatchOpsDialog::batchCompleted, parent, [callbacks](int, int) {
            if (callbacks.refreshCurrent) callbacks.refreshCurrent();
        });
        dlg->open();
    });
    batchAct->setEnabled(hasBucket && !selKeys.isEmpty() && prof.provider != quesail::ObjectStorageProvider::WebDav);

    const bool canQueryFile = hasBucket && selKeys.size() == 1 && quesail::isQueryableObjectStorageFile(selKeys.first());
    auto *sqlAct = menu.addAction(quesail::trText(QStringLiteral("复制 DuckDB SQL 查询")), parent, [prof, bucket, selKeys] {
        if (selKeys.isEmpty()) return;
        const QString uri = quesail::buildS3Uri(bucket, selKeys.first());
        QApplication::clipboard()->setText(quesail::buildDuckDbQueryForObjectPath(uri, bucket, selKeys.first()));
    });
    sqlAct->setEnabled(canQueryFile);

    menu.addSeparator();
    const QString dataDir = callbacks.dataDirectory ? callbacks.dataDirectory() : QString{};
    ObjectStorageBookmarkStore store(dataDir);
    auto *addBm = menu.addAction(quesail::trText(QStringLiteral("收藏当前路径")), parent, [parent, dataDir, prof, bucket, prefix] {
        if (bucket.isEmpty() || dataDir.isEmpty()) return;
        bool ok = false;
        const QString label = QInputDialog::getText(parent, quesail::trText(QStringLiteral("收藏当前路径")),
                                                    quesail::trText(QStringLiteral("书签名称")),
                                                    QLineEdit::Normal, bucket + QLatin1Char('/') + prefix, &ok).trimmed();
        if (!ok) return;
        ObjectStorageBookmarkStore s(dataDir);
        s.addBookmark(ObjectStorageBookmark{prof.id, bucket, prefix, label});
    });
    addBm->setEnabled(hasBucket && !dataDir.isEmpty());

    const auto bms = store.bookmarks(prof.id);
    if (!bms.isEmpty()) {
        auto *bmMenu = menu.addMenu(quesail::trText(QStringLiteral("路径书签")));
        for (const auto &bm : bms) {
            bmMenu->addAction(bm.label, parent, [callbacks, bm] {
                if (callbacks.navigateTo) callbacks.navigateTo(bm.bucket, bm.prefix);
            });
        }
    }

    menu.exec(globalPos);
}

void startWebDavListRequest(QNetworkAccessManager *network,
                            const quesail::ObjectStorageProfile &profile,
                            const QString &bucket,
                            const QString &prefix,
                            QObject *context,
                            std::function<void(const QVector<quesail::ObjectStorageEntry> &entries, const QString &error)> done) {
    if (!network) return;
    QNetworkRequest req = makeObjectStorageWebDavRequest(profile, bucket, prefix, QByteArrayLiteral("1"));
    req.setRawHeader("Content-Type", "application/xml; charset=utf-8");
    const QByteArray body = QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"utf-8\"?><d:propfind xmlns:d=\"DAV:\"><d:allprop/></d:propfind>");
    auto *buf = new QBuffer(context);
    buf->setData(body);
    buf->open(QIODevice::ReadOnly);
    auto *reply = network->sendCustomRequest(req, QByteArrayLiteral("PROPFIND"), buf);
    buf->setParent(reply);
    attachDavSsl(reply, profile.ignoreSslErrors);
    const QString reqPath = req.url().path();
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, reqPath, done = std::move(done)] {
        const QByteArray resp = reply->readAll();
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString errStr = reply->errorString();
        reply->deleteLater();
        if (code >= 400 || (code == 0 && !errStr.isEmpty())) {
            done({}, code > 0 ? QStringLiteral("HTTP %1: %2").arg(code).arg(errStr) : errStr);
            return;
        }
        done(quesail::parseWebDavPropfindXml(resp, reqPath), {});
    });
}

void startWebDavMkcolRequest(QNetworkAccessManager *network,
                             const quesail::ObjectStorageProfile &profile,
                             const QString &bucket,
                             const QString &folderKey,
                             QObject *context,
                             std::function<void(bool ok, const QString &error)> done) {
    if (!network) return;
    QNetworkRequest req = makeObjectStorageWebDavRequest(profile, bucket, folderKey);
    auto *reply = network->sendCustomRequest(req, QByteArrayLiteral("MKCOL"));
    attachDavSsl(reply, profile.ignoreSslErrors);
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, done = std::move(done)] {
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString errStr = reply->errorString();
        reply->deleteLater();
        done(code < 400, code >= 400 ? QStringLiteral("HTTP %1: %2").arg(code).arg(errStr) : QString{});
    });
}

void startWebDavDeleteRequest(QNetworkAccessManager *network,
                              const quesail::ObjectStorageProfile &profile,
                              const QString &bucket,
                              const QString &key,
                              QObject *context,
                              std::function<void(bool ok, const QString &error)> done) {
    if (!network) return;
    QNetworkRequest req = makeObjectStorageWebDavRequest(profile, bucket, key);
    auto *reply = network->deleteResource(req);
    attachDavSsl(reply, profile.ignoreSslErrors);
    QObject::connect(reply, &QNetworkReply::finished, context, [reply, done = std::move(done)] {
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString errStr = reply->errorString();
        reply->deleteLater();
        done(code < 400, code >= 400 ? QStringLiteral("HTTP %1: %2").arg(code).arg(errStr) : QString{});
    });
}

} // namespace quesail::ui

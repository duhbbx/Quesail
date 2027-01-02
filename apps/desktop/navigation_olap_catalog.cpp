// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window.hpp"

#include "catalog_node_context.hpp"
#include "connection_controller.hpp"
#include "database_job.hpp"
#include "doris_catalog_dialogs.hpp"
#include "message_dialog.hpp"
#include "navigation_pane.hpp"
#include "query_session_controller.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/node_action_policy.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/olap_workbench.hpp"

#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QTreeWidgetItem>
#include <algorithm>
#include <stdexcept>

using namespace quesail;

void MainWindow::handleOlapCatalogAction(QTreeWidgetItem *item, NodeAction action) {
    if (!item || service_.busy())
        return;
    const CatalogNode node = ui::resolveCatalogNodeFromTreeItem(item);
    const QString id = ui::resolveProfileIdFromTreeItem(item);
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](const ConnectionProfile &p) { return p.id == id; });
    if (it == profiles_.end() || !hasOlapWorkbench(it->driver))
        return;

    auto findFolderItem = [&]() -> QTreeWidgetItem * {
        if (node.kind == QLatin1String("externalCatalogs"))
            return item;
        return navigation_->findCatalogItem(id, [](const CatalogNode &n) {
            return n.kind == QLatin1String("externalCatalogs");
        });
    };

    if (node.kind == QLatin1String("externalCatalogs") && action == NodeAction::NewSource) {
        if (it->readOnly || !promptPassword(*it))
            return;
        DorisCreateCatalogDialog dialog(*it, this);
        if (dialog.exec() != QDialog::Accepted)
            return;
        if (auto *folder = findFolderItem()) {
            navigation_->expandCatalog(folder, true, true);
            folder->setExpanded(true);
        }
        status_->setText(quesail::trText(QStringLiteral("Catalog 已创建：%1")).arg(dialog.createdCatalogName()));
        return;
    }

    const QString catName = olapCatalogName(node);
    if (node.kind == QLatin1String("externalCatalog") && action == NodeAction::OpenDatabase) {
        if (catName.isEmpty())
            return;
        const QString activeCat = parseOlapCatalogDatabase(it->database).catalog;
        const bool isDefault = !activeCat.isEmpty() && catName.compare(activeCat, Qt::CaseInsensitive) == 0;
        it->database = isDefault ? QString{} : encodeOlapCatalogDatabase(catName, {});
        saveWorkspace();
        if (querySessions_)
            querySessions_->disconnectProfile(id);
        if (auto *folder = findFolderItem()) {
            navigation_->expandCatalog(folder, true, true);
            folder->setExpanded(true);
        }
        status_->setText(isDefault
                             ? quesail::trText(QStringLiteral("已切回内置 Catalog"))
                             : quesail::trText(QStringLiteral("已设为默认 Catalog：%1")).arg(catName));
        return;
    }

    if (node.kind == QLatin1String("externalCatalog") && action == NodeAction::NewDatabase) {
        if (it->readOnly || catName.isEmpty() || !promptPassword(*it))
            return;
        DorisExternalDatabaseDialog dialog(*it, catName, this);
        if (dialog.exec() != QDialog::Accepted)
            return;
        navigation_->expandCatalog(item, true, true);
        item->setExpanded(true);
        status_->setText(quesail::trText(QStringLiteral("数据库已创建：%1.%2"))
                             .arg(catName, dialog.createdDatabaseName()));
        return;
    }

    if (node.kind == QLatin1String("externalCatalog") && action == NodeAction::DropNamespace) {
        if (it->readOnly || catName.isEmpty() || !promptPassword(*it))
            return;
        QString sql;
        try {
            sql = buildOlapDropCatalogSql(it->driver, catName);
        } catch (const std::exception &ex) {
            showError(quesail::trText(QStringLiteral("无法删除 Catalog")), QString::fromUtf8(ex.what()));
            return;
        }
        const auto reply = ui::MessageDialog::question(
            this,
            quesail::trText(QStringLiteral("删除 Catalog")),
            quesail::trText(QStringLiteral("确定删除外部 Catalog「%1」？将执行：\n%2")).arg(catName, sql),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (reply != QMessageBox::Yes)
            return;
        ConnectionProfile target = *it;
        target.database.clear();
        QPointer<MainWindow> self(this);
        runDatabaseJob(
            this,
            [target, sql] {
                const auto db = connectDatabase(target);
                const auto res = db->execute(sql, {16, 65536, 4096}, cancellation());
                if (res.cancelled)
                    throw std::runtime_error(quesail::trText(QStringLiteral("操作已取消")).toStdString());
                if (!res.error.isEmpty())
                    throw std::runtime_error(res.error.toStdString());
                return true;
            },
            [self, id, catName](std::optional<bool> ok, const QString &err) {
                if (!self)
                    return;
                if (!ok || !err.isEmpty()) {
                    self->showError(quesail::trText(QStringLiteral("删除 Catalog 失败")), err);
                    return;
                }
                auto cur = std::find_if(self->profiles_.begin(), self->profiles_.end(),
                                        [&](const ConnectionProfile &p) { return p.id == id; });
                if (cur != self->profiles_.end() &&
                    parseOlapCatalogDatabase(cur->database).catalog.compare(catName, Qt::CaseInsensitive) == 0) {
                    cur->database.clear();
                    self->saveWorkspace();
                }
                if (auto *folder = self->navigation_->findCatalogItem(id, [](const CatalogNode &n) {
                        return n.kind == QLatin1String("externalCatalogs");
                    })) {
                    self->navigation_->expandCatalog(folder, true, true);
                    folder->setExpanded(true);
                }
                self->status_->setText(quesail::trText(QStringLiteral("Catalog 已删除：%1")).arg(catName));
            });
        return;
    }

    if (node.kind == QLatin1String("externalCatalogDb") && action == NodeAction::DropNamespace) {
        const QString dbName = node.database.trimmed().isEmpty() ? node.object.trimmed() : node.database.trimmed();
        if (it->readOnly || catName.isEmpty() || dbName.isEmpty() || !promptPassword(*it))
            return;
        QString sql;
        try {
            sql = buildOlapDropDatabaseSql(it->driver, catName, dbName);
        } catch (const std::exception &ex) {
            showError(quesail::trText(QStringLiteral("无法删除数据库")), QString::fromUtf8(ex.what()));
            return;
        }
        const auto reply = ui::MessageDialog::question(
            this,
            quesail::trText(QStringLiteral("删除数据库")),
            quesail::trText(QStringLiteral("确定删除外部数据库「%1.%2」？将执行：\n%3")).arg(catName, dbName, sql),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
        if (reply != QMessageBox::Yes)
            return;
        ConnectionProfile target = *it;
        target.database.clear();
        QPointer<MainWindow> self(this);
        runDatabaseJob(
            this,
            [target, sql] {
                const auto db = connectDatabase(target);
                const auto res = db->execute(sql, {16, 65536, 4096}, cancellation());
                if (res.cancelled)
                    throw std::runtime_error(quesail::trText(QStringLiteral("操作已取消")).toStdString());
                if (!res.error.isEmpty())
                    throw std::runtime_error(res.error.toStdString());
                return true;
            },
            [self, id, catName, dbName](std::optional<bool> ok, const QString &err) {
                if (!self)
                    return;
                if (!ok || !err.isEmpty()) {
                    self->showError(quesail::trText(QStringLiteral("删除数据库失败")), err);
                    return;
                }
                if (auto *catItem = self->navigation_->findCatalogItem(id, [catName](const CatalogNode &n) {
                        return n.kind == QLatin1String("externalCatalog") &&
                               olapCatalogName(n).compare(catName, Qt::CaseInsensitive) == 0;
                    })) {
                    self->navigation_->expandCatalog(catItem, true, true);
                    catItem->setExpanded(true);
                }
                self->status_->setText(quesail::trText(QStringLiteral("数据库已删除：%1.%2")).arg(catName, dbName));
            });
    }
}

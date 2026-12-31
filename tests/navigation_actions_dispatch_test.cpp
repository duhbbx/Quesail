// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "catalog_surface_spec.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/types.hpp"
#include <QMenu>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtTest>
#include <memory>

class NavigationActionsDispatchTest final : public QObject {
    Q_OBJECT
private slots:
    void populateContextMenuHasCleanStructureAcrossDrivers() {
        using namespace quesail;
        const QVector<DatabaseKind> drivers{
            DatabaseKind::SQLite, DatabaseKind::MySQL, DatabaseKind::PostgreSQL,
            DatabaseKind::OpenGauss, DatabaseKind::Oracle, DatabaseKind::Redis,
            DatabaseKind::MongoDb, DatabaseKind::Cassandra, DatabaseKind::Kafka,
            DatabaseKind::Consul, DatabaseKind::Nacos};
        const QStringList kinds{
            QStringLiteral("connection"), QStringLiteral("group"),
            QStringLiteral("database"), QStringLiteral("schema"),
            QStringLiteral("table"), QStringLiteral("view"),
            QStringLiteral("constraint"), QStringLiteral("index"),
            QStringLiteral("column")};

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVector<ConnectionProfile> profiles;
        for (int i = 0; i < drivers.size(); ++i) {
            ConnectionProfile p;
            p.id = QStringLiteral("conn-%1").arg(i);
            p.name = QStringLiteral("Test-%1").arg(databaseKindKey(drivers.at(i)));
            p.driver = drivers.at(i);
            profiles << p;
        }
        ProfileStore(localStorePath(dir.path())).save(profiles);
        MainWindow window(dir.path(), nullptr, nullptr, /*autoConnectOnStartup=*/false);
        auto *nav = window.findChild<NavigationPane *>(QStringLiteral("navigationPane"));
        QVERIFY(nav);
        auto *tree = nav->findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
        QVERIFY(tree);

        for (int i = 0; i < drivers.size(); ++i) {
            const auto drv = drivers.at(i);
            const auto &p = profiles.at(i);
            for (const auto &kind : kinds) {
                QTreeWidgetItem root(QStringList{p.name});
                root.setData(0, Qt::UserRole, p.id);
                QTreeWidgetItem *target = &root;
                std::unique_ptr<QTreeWidgetItem> child;
                if (kind == QLatin1String("group")) {
                    root.setData(0, Qt::UserRole + 1, QStringLiteral("group"));
                } else if (kind != QLatin1String("connection")) {
                    CatalogNode n;
                    n.kind = kind;
                    n.database = QStringLiteral("app_db");
                    n.schema = QStringLiteral("app");
                    n.object = n.name = QStringLiteral("obj_1");
                    child = std::make_unique<QTreeWidgetItem>(&root, QStringList{n.name});
                    child->setData(0, Qt::UserRole, p.id);
                    child->setData(0, Qt::UserRole + 2, QVariant::fromValue(n));
                    target = child.get();
                }

                QMenu menu;
                nav->populateContextMenu(&menu, target);
                const auto actions = menu.actions();
                bool prevSep = true;
                for (const auto *act : actions) {
                    if (!act->isVisible()) continue;
                    if (act->isSeparator()) {
                        QVERIFY2(!prevSep, qPrintable(databaseKindKey(drv) + QLatin1Char('/') + kind + QStringLiteral(" leading/double sep")));
                        prevSep = true;
                    } else {
                        QVERIFY2(!act->text().trimmed().isEmpty(), qPrintable(databaseKindKey(drv) + QLatin1Char('/') + kind + QStringLiteral(" empty action text")));
                        prevSep = false;
                    }
                }
                if (drv == DatabaseKind::OpenGauss && kind == QLatin1String("constraint")) {
                    const QString newQueryText = quesail::trText(QStringLiteral("新建查询"));
                    for (const auto *act : actions) {
                        QVERIFY2(act->text() != newQueryText, "openGauss constraint must not show 新建查询");
                    }
                }
                if (drv == DatabaseKind::OpenGauss && kind == QLatin1String("index")) {
                    const QString manageText = quesail::trText(QStringLiteral("管理表空间"));
                    const QString moveText = quesail::trText(QStringLiteral("迁移表空间"));
                    bool sawMove = false;
                    for (const auto *act : actions) {
                        QVERIFY2(act->text() != manageText, "openGauss index should show 迁移表空间");
                        if (act->text() == moveText) sawMove = true;
                    }
                    QVERIFY(sawMove);
                }
            }
        }
    }

    void newlyUnifiedPreviewableKindsActivateAsPreview() {
        using namespace quesail;
        const QStringList previewKinds{
            QStringLiteral("externalCatalogTable"), QStringLiteral("hivePartition"),
            QStringLiteral("impalaPartition"), QStringLiteral("iotdbDevice"),
            QStringLiteral("cnosStream"), QStringLiteral("tdStream"),
            QStringLiteral("neoLabel"), QStringLiteral("neoType"),
            QStringLiteral("nebulaTag"), QStringLiteral("nebulaEdge"),
            QStringLiteral("apolloItem"), QStringLiteral("zooNode"),
            QStringLiteral("cassandraTable"), QStringLiteral("kylinLogicalView"),
            QStringLiteral("kylinInternalTable")};
        for (const auto &kind : previewKinds) {
            CatalogNode node;
            node.kind = kind;
            node.name = QStringLiteral("sample");
            node.expandable = false;
            QCOMPARE(resolveCatalogActivation(node, DatabaseKind::Unknown, false),
                     CatalogActivationAction::PreviewNode);
        }
    }
};

QTEST_MAIN(NavigationActionsDispatchTest)
#include "navigation_actions_dispatch_test.moc"

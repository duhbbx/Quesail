// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "api_gateway_workbench_pane.hpp"
#include "catalog_surface_spec.hpp"
#include "chrome_buttons.hpp"
#include "cloud_table_workbench_pane.hpp"
#include "connection_categories.hpp"
#include "connection_dialog.hpp"
#include "data_surface_spec.hpp"
#include "dgraph_workbench_pane.hpp"
#include "emqx_workbench_pane.hpp"
#include "jenkins_workbench_pane.hpp"
#include "kv_browser_pane.hpp"
#include "local_kv_browser_pane.hpp"
#include "mq_workbench_pane.hpp"
#include "object_storage_pane.hpp"
#include "obs_ops_workbench_pane.hpp"
#include "oci_registry_pane.hpp"
#include "query_pane.hpp"
#include "query_surface_spec.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database_export_tools.hpp"
#include "quesail/database_types.hpp"
#include "quesail/dump_config.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "redis_browser_pane.hpp"
#include "schema_registry_pane.hpp"
#include "theme_style.hpp"
#include "tikv_pd_workbench_pane.hpp"
#include "tracing_workbench_pane.hpp"
#include "vespa_workbench_pane.hpp"

#include <QApplication>
#include <QIcon>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <memory>
#include <vector>

using namespace quesail;
using namespace quesail::ui;

namespace {

int countVisiblePixels(const QImage &img) {
    int count = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            if (qAlpha(img.pixel(x, y)) > 0)
                ++count;
        }
    }
    return count;
}

ConnectionProfile dummyProfile(DatabaseKind kind, const QString &dirPath) {
    ConnectionProfile p;
    p.id = QStringLiteral("smoke-%1").arg(databaseKindKey(kind));
    p.name = databaseKindName(kind);
    p.driver = kind;
    p.credentialSource = CredentialSource::Prompt;
    p.password = QStringLiteral("SmokeSecret!99");
    if (isFileDatabase(kind) || isLocalKvDatabase(kind)) {
        p.database = dirPath + QLatin1Char('/') + databaseKindKey(kind) + QStringLiteral(".db");
    } else {
        p.host = QStringLiteral("127.0.0.1");
        p.port = 12345;
        p.database = QStringLiteral("demo");
        p.user = QStringLiteral("tester");
    }
    return p;
}

QSet<NodeAction> connectionManagementActions() {
    return {
        NodeAction::Connect,
        NodeAction::Disconnect,
        NodeAction::DeleteConnection,
        NodeAction::EditConnection,
        NodeAction::DuplicateConnection,
        NodeAction::RenameConnection,
        NodeAction::ExportConnection,
        NodeAction::ViewConnection,
    };
}

} // namespace

class AllConnectorsUiSmokeTest final : public QObject {
    Q_OBJECT

private slots:
    void allDatabaseKindsMetadataIconsAndCategoriesValid() {
        const auto kinds = allDatabaseKinds();
        QVERIFY2(int(kinds.size()) >= 200,
                 qPrintable(QStringLiteral("Expected >=200 database kinds, got %1").arg(int(kinds.size()))));

        QSet<QString> seenKeys;
        QStringList problems;
        for (const DatabaseKind k : kinds) {
            const QString key = databaseKindKey(k);
            const QString name = databaseKindName(k);
            if (key.isEmpty())
                problems << QStringLiteral("empty key for kind %1").arg(int(k));
            else if (seenKeys.contains(key))
                problems << QStringLiteral("duplicate key: %1").arg(key);
            seenKeys.insert(key);

            if (name.isEmpty())
                problems << QStringLiteral("empty name for %1").arg(key);

            const ConnectionCategory cat = connectionCategory(k);
            Q_UNUSED(cat);

            const QIcon icon = databaseIcon(k);
            if (icon.isNull()) {
                problems << QStringLiteral("null icon for %1").arg(key);
                continue;
            }
            const QImage img = icon.pixmap(24, 24).toImage().convertToFormat(QImage::Format_ARGB32);
            if (countVisiblePixels(img) == 0)
                problems << QStringLiteral("blank/transparent icon for %1").arg(key);
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    void connectionDialogRoundTripAndZeroLeakAcrossAllKinds() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryService service;
        const auto kinds = allDatabaseKinds();
        QStringList problems;

        for (const DatabaseKind k : kinds) {
            const ConnectionProfile initial = dummyProfile(k, dir.path());
            ConnectionDialog dlg(initial, false, {}, service, nullptr, false, false);
            const ConnectionProfile out = dlg.profile();
            if (out.driver != k) {
                problems << QStringLiteral("%1: driver mismatch (%2 != %3)")
                                .arg(databaseKindKey(k))
                                .arg(int(out.driver))
                                .arg(int(k));
            }
            const QJsonObject json = connectionOptionsJson(out);
            const QByteArray raw = QJsonDocument(json).toJson(QJsonDocument::Compact);
            if (raw.contains("SmokeSecret!99"))
                problems << QStringLiteral("%1: plaintext password leaked in connectionOptionsJson").arg(databaseKindKey(k));

            ConnectionProfile reloaded = out;
            reloaded.password.clear();
            readConnectionOptions(reloaded, json);
            if (reloaded.driver != k)
                problems << QStringLiteral("%1: driver changed after JSON round-trip").arg(databaseKindKey(k));
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    void navigationNodeActionsAndSurfaceSpecsClosedLoop() {
        const auto kinds = allDatabaseKinds();
        const QSet<NodeAction> forbiddenOnObjects = connectionManagementActions();
        const QStringList objectKinds = QStringList{
            QStringLiteral("database"),
            QStringLiteral("schema"),
            QStringLiteral("tables"),
            QStringLiteral("table"),
            QStringLiteral("view"),
        };

        QStringList problems;
        for (const DatabaseKind k : kinds) {
            const QString key = databaseKindKey(k);
            CatalogNode connNode;
            connNode.kind = QStringLiteral("connection");
            connNode.name = key;
            (void)nodeActions(connNode, true, k);

            for (const QString &kindName : objectKinds) {
                CatalogNode n;
                n.kind = kindName;
                n.database = QStringLiteral("app_db");
                n.schema = QStringLiteral("app_schema");
                n.object = QStringLiteral("sample_obj");
                n.name = QStringLiteral("sample_obj");
                const QVector<NodeAction> actions = nodeActions(n, true, k);
                for (const NodeAction a : actions) {
                    if (forbiddenOnObjects.contains(a)) {
                        problems << QStringLiteral("%1/%2 leaked connection-management action %3")
                                        .arg(key, kindName)
                                        .arg(int(a));
                    }
                    if (kindName == QLatin1String("database") && a == NodeAction::DumpDatabaseSql) {
                        const bool handled = isRedisFamily(k) || isMongoFamily(k) ||
                                             k == DatabaseKind::Neo4j ||
                                             supportsDatabaseSqlDump(k, false, true) ||
                                             supportsDatabaseSqlDump(k, false, false) ||
                                             supportsConfigurableDump(k);
                        if (!handled) {
                            problems << QStringLiteral("%1 exposes DumpDatabaseSql on database with no handler").arg(key);
                        }
                    }
                }
            }

            // Surface specs must always succeed cleanly with non-empty labels.
            const QuerySurfaceSpec qSpec = querySurfaceSpec(k, false, false, hasQuerySurfaceCompiler(k));
            if (qSpec.languageName.isEmpty())
                problems << QStringLiteral("%1: empty querySurfaceSpec languageName").arg(key);

            CatalogNode tblNode;
            tblNode.kind = QStringLiteral("table");
            tblNode.object = QStringLiteral("sample_tbl");
            const DataSurfaceSpec dSpec = dataSurfaceSpec(k, tblNode, false, false);
            if (dSpec.criteriaButtonLabelKey.isEmpty() || dSpec.viewQueryButtonLabelKey.isEmpty())
                problems << QStringLiteral("%1: empty dataSurfaceSpec label").arg(key);

            ConnectionProfile prof = dummyProfile(k, QStringLiteral("/tmp"));
            const QueryScopeSpec sSpec = queryScopeSpec(prof, true);
            Q_UNUSED(sSpec);
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    void workspacePanesInstantiateAndCycleFourThemes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryService service;
        const QString prevTheme = quesail::currentThemeId();
        const auto resolveNoop = []() -> std::optional<ConnectionProfile> { return std::nullopt; };

        auto makePaneProfile = [&](DatabaseKind k) {
            return dummyProfile(k, dir.path());
        };

        std::vector<std::unique_ptr<QWidget>> panes;
        panes.push_back(std::make_unique<QueryPane>(QVector<ConnectionProfile>{makePaneProfile(DatabaseKind::PostgreSQL)},
                                                    WorkspaceTabKind::Query));
        panes.push_back(std::make_unique<KvBrowserPane>(makePaneProfile(DatabaseKind::Etcd), service, resolveNoop,
                                                        [](const QString &) {}, [] {}));
        panes.push_back(std::make_unique<RedisBrowserPane>(makePaneProfile(DatabaseKind::Redis), service, resolveNoop,
                                                           [](QVector<QByteArray>) {}, nullptr));
        panes.push_back(std::make_unique<ObjectStoragePane>(makePaneProfile(DatabaseKind::MinIo)));
        panes.push_back(std::make_unique<MqWorkbenchPane>(makePaneProfile(DatabaseKind::Kafka), service, resolveNoop,
                                                          [](const QString &) {}, [] {}));
        panes.push_back(std::make_unique<ObsOpsWorkbenchPane>(makePaneProfile(DatabaseKind::Grafana)));
        panes.push_back(std::make_unique<ApiGatewayWorkbenchPane>(makePaneProfile(DatabaseKind::Kong)));
        panes.push_back(std::make_unique<CloudTableWorkbenchPane>(makePaneProfile(DatabaseKind::Airtable)));
        panes.push_back(std::make_unique<LocalKvBrowserPane>());
        panes.push_back(std::make_unique<SchemaRegistryPane>(makePaneProfile(DatabaseKind::SchemaRegistry)));
        panes.push_back(std::make_unique<OciRegistryPane>(makePaneProfile(DatabaseKind::DockerRegistry)));
        panes.push_back(std::make_unique<TracingWorkbenchPane>(makePaneProfile(DatabaseKind::Jaeger)));
        panes.push_back(std::make_unique<VespaWorkbenchPane>(makePaneProfile(DatabaseKind::Vespa)));
        panes.push_back(std::make_unique<DgraphWorkbenchPane>(makePaneProfile(DatabaseKind::Dgraph)));
        panes.push_back(std::make_unique<TiKvPdWorkbenchPane>(makePaneProfile(DatabaseKind::TiKvPd)));
        panes.push_back(std::make_unique<EmqxWorkbenchPane>(makePaneProfile(DatabaseKind::Emqx)));
        panes.push_back(std::make_unique<JenkinsWorkbenchPane>(makePaneProfile(DatabaseKind::Jenkins)));

        const QStringList themeIds = builtinThemeIds();
        QVERIFY(int(themeIds.size()) >= 4);

        for (const auto &panePtr : panes) {
            QWidget *pane = panePtr.get();
            QVERIFY(pane != nullptr);
            pane->resize(960, 620);
            pane->show();
            for (const QString &themeId : themeIds) {
                quesail::setCurrentThemeId(themeId);
                applyTheme(pane);
                QApplication::processEvents();
            }
            pane->close();
        }
        quesail::setCurrentThemeId(prevTheme);
    }
};

QTEST_MAIN(AllConnectorsUiSmokeTest)
#include "all_connectors_ui_smoke_test.moc"

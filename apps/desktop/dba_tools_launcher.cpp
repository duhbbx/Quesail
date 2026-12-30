// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_tools_launcher.hpp"
#include "cn_pg_tools_pane.hpp"
#include "dba_live_monitor_pane.hpp"
#include "dba_health_report_pane.hpp"
#include "main_window.hpp"
#include "main_window_wave2_tools.hpp"
#include "quesail/database_storage_usage.hpp"

#include "components.hpp"
#include "dba_cluster_attach.hpp"
#include "dba_tools_dialogs.hpp"
#include "mariadb_tools_dialog.hpp"
#include "quesail/cassandra_dba.hpp"
#include "quesail/cluster_broadcast.hpp"
#include "quesail/cluster_monitors.hpp"
#include "quesail/cn_pg_dba.hpp"
#include "quesail/dameng_dba.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/dba_live_monitor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/oracle_dba.hpp"
#include "quesail/sqlserver_dba.hpp"
#include "quesail/table_crud_templates.hpp"

#include <QAction>
#include <QMenu>
#include <stdexcept>

namespace quesail::ui {
namespace {

using Icon = QuickActionIcon;

bool isPostgresDbaTarget(DatabaseKind kind) {
    return kind == DatabaseKind::PostgreSQL ||
           kind == DatabaseKind::CustomPostgres ||
           kind == DatabaseKind::TimescaleDb ||
           kind == DatabaseKind::PolarDbPostgres;
}

bool isMysqlDbaTarget(DatabaseKind kind) {
    return kind == DatabaseKind::MySQL ||
           kind == DatabaseKind::CustomMySql ||
           kind == DatabaseKind::MariaDB ||
           kind == DatabaseKind::PolarDbMySql ||
           kind == DatabaseKind::GreatSql ||
           kind == DatabaseKind::Dolt ||
           kind == DatabaseKind::GoldenDb ||
           kind == DatabaseKind::TdSql;
}

bool isCnPgDbaTarget(DatabaseKind kind) {
    return kind == DatabaseKind::Kingbase ||
           kind == DatabaseKind::OpenGauss ||
           kind == DatabaseKind::GaussDb ||
           kind == DatabaseKind::MogDb;
}

void addDbaAction(QMenu *menu,
                  const QString &label,
                  const QString &objectName,
                  QWidget *parent,
                  std::function<void()> onTrigger) {
    QAction *action = addIconAction(*menu, Icon::Settings, label, parent, std::move(onTrigger));
    if (action)
        action->setObjectName(objectName);
}

void openDbaDialogForProfile(const ConnectionProfile &profile, QWidget *parent) {
    switch (profile.driver) {
    case DatabaseKind::SQLServer:
        (new SqlServerToolsDialog(profile, parent))->show();
        break;
    case DatabaseKind::Dameng:
        (new DamengToolsDialog(profile, parent))->show();
        break;
    case DatabaseKind::Oracle:
        (new OracleToolsDialog(profile, parent))->show();
        break;
    default:
        break;
    }
}

void addScriptAction(
    QMenu *menu,
    Icon icon,
    const QString &label,
    const QString &objectName,
    QWidget *parent,
    const std::function<QString()> &buildSql,
    const std::function<void(const QString &title, const QString &sql)> &openInQueryTab) {
    if (!openInQueryTab)
        return;
    QAction *action = addIconAction(*menu, icon, label, parent, [buildSql, openInQueryTab, label] {
        try {
            const QString sql = buildSql();
            if (!sql.trimmed().isEmpty())
                openInQueryTab(label, sql);
        } catch (const std::exception &ex) {
            openInQueryTab(
                label,
                quesail::trText(QStringLiteral("-- 生成脚本失败：%1\n")).arg(QString::fromUtf8(ex.what())));
        }
    });
    if (action)
        action->setObjectName(objectName);
}

void openCnPgToolsTarget(const ConnectionProfile &profile, QWidget *parent, int initialPage = 0) {
    if (auto *mainWin = parent ? qobject_cast<MainWindow *>(parent->window()) : nullptr) {
        openCnPgToolsPane(mainWin, profile, initialPage);
        return;
    }
    auto *dlg = new CnPgToolsDialog(profile, parent);
    if (initialPage >= 0)
        dlg->switchToPage(initialPage);
    dlg->show();
}

} // namespace

void attachDbaToolsMenuActions(QMenu *menu, const ConnectionProfile &profile, QWidget *parent) {
    if (!menu)
        return;
    const DatabaseKind driver = profile.driver;
    if (quesail::supportsDatabaseStorageUsage(driver)) {
        if (auto *mainWin = parent ? qobject_cast<MainWindow *>(parent->window()) : nullptr) {
            addDbaAction(menu, quesail::trText(QStringLiteral("磁盘与内存占用")),
                         QStringLiteral("databaseStorageUsageAction"), parent,
                         [mainWin, pid = profile.id, db = profile.database] {
                             quesail::ui::openDatabaseStoragePane(mainWin, pid, db);
                         });
        }
    }
    if (driver == DatabaseKind::Firebird) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Firebird 运维与服务工具")),
                     QStringLiteral("firebirdToolsAction"), parent,
                     [profile, parent] { (new FirebirdToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::SQLite) {
        addDbaAction(menu, quesail::trText(QStringLiteral("SQLite 运维与诊断工具")),
                     QStringLiteral("sqliteToolsAction"), parent,
                     [profile, parent] { (new SqliteToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::DuckDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("DuckDB 运维与诊断工具")),
                     QStringLiteral("duckDbToolsAction"), parent,
                     [profile, parent] { (new DuckDbToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::SQLServer) {
        addDbaAction(menu, quesail::trText(QStringLiteral("SQL Server 运维与诊断工具")),
                     QStringLiteral("sqlServerToolsAction"), parent,
                     [profile, parent] { (new SqlServerToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Dameng) {
        addDbaAction(menu, quesail::trText(QStringLiteral("达梦运维与诊断工具")),
                     QStringLiteral("damengToolsAction"), parent,
                     [profile, parent] { (new DamengToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Oracle) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Oracle 运维与诊断工具")),
                     QStringLiteral("oracleToolsAction"), parent,
                     [profile, parent] { (new OracleToolsDialog(profile, parent))->show(); });
    } else if (isPostgresDbaTarget(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("PostgreSQL 运维与诊断工具")),
                     QStringLiteral("postgresToolsAction"), parent,
                     [profile, parent] { (new PostgresToolsDialog(profile, parent))->show(); });
    } else if (isMysqlDbaTarget(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("MySQL / MariaDB 运维与诊断工具")),
                     QStringLiteral("mysqlToolsAction"), parent,
                     [profile, parent] { (new MysqlToolsDialog(profile, parent))->show(); });
        if (driver == DatabaseKind::MariaDB) {
            addDbaAction(menu, quesail::trText(QStringLiteral("MariaDB 运维与诊断工具")),
                         QStringLiteral("mariaDbToolsAction"), parent,
                         [profile, parent] { (new MariaDbToolsDialog(profile, profile.database, parent))->show(); });
        } else if (driver == DatabaseKind::GoldenDb || driver == DatabaseKind::TdSql) {
            addDbaAction(menu, quesail::trText(QStringLiteral("分布式 MySQL 运维与诊断工具")),
                         QStringLiteral("distMysqlToolsAction"), parent,
                         [profile, parent] { (new DistMysqlToolsDialog(profile, parent))->show(); });
        }
    } else if (driver == DatabaseKind::OceanBase || driver == DatabaseKind::OceanBaseOracle) {
        addDbaAction(menu, quesail::trText(QStringLiteral("OceanBase 运维与诊断工具")),
                     QStringLiteral("oceanBaseToolsAction"), parent,
                     [profile, parent] { (new OceanBaseToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::TiDB) {
        addDbaAction(menu, quesail::trText(QStringLiteral("TiDB 运维与诊断工具")),
                     QStringLiteral("tidbToolsAction"), parent,
                     [profile, parent] { (new TidbToolsDialog(profile, parent))->show(); });
    } else if (isCnPgDbaTarget(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("国产 PG 运维与诊断工具")),
                     QStringLiteral("cnPgToolsAction"), parent,
                     [profile, parent] { openCnPgToolsTarget(profile, parent, 0); });
        if (isGaussFamilyEngine(driver)) {
            addIconAction(*menu, Icon::Dashboard,
                          quesail::trText(QStringLiteral("集群监控与资源")),
                          parent, [profile, parent] {
                              openCnPgToolsTarget(profile, parent, 4);
                          })->setObjectName(QStringLiteral("openGaussClusterMonitorAction"));
            addIconAction(*menu, Icon::Run,
                          quesail::trText(QStringLiteral("集群 SQL 广播")),
                          parent, [profile, parent] {
                              openCnPgToolsTarget(profile, parent, 5);
                          })->setObjectName(QStringLiteral("openGaussClusterBroadcastAction"));
        }
    } else if (isCqlFamily(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Cassandra / ScyllaDB 运维与诊断工具")),
                     QStringLiteral("cassandraToolsAction"), parent,
                     [profile, parent] { (new CassandraToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::ClickHouse) {
        addDbaAction(menu, quesail::trText(QStringLiteral("ClickHouse 运维与诊断工具")),
                     QStringLiteral("clickHouseToolsAction"), parent,
                     [profile, parent] { (new ClickHouseToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Doris || driver == DatabaseKind::StarRocks || driver == DatabaseKind::SelectDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Doris / StarRocks 运维与诊断工具")),
                     QStringLiteral("dorisToolsAction"), parent,
                     [profile, parent] { (new DorisToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Db2) {
        addDbaAction(menu, quesail::trText(QStringLiteral("IBM Db2 运维与诊断工具")),
                     QStringLiteral("db2ToolsAction"), parent,
                     [profile, parent] { (new Db2ToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::SapHana) {
        addDbaAction(menu, quesail::trText(QStringLiteral("SAP HANA 运维与诊断工具")),
                     QStringLiteral("sapHanaToolsAction"), parent,
                     [profile, parent] { (new SapHanaToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::CockroachDb || driver == DatabaseKind::YugabyteDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("NewSQL 运维与诊断工具")),
                     QStringLiteral("newSqlToolsAction"), parent,
                     [profile, parent] { (new NewSqlToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Snowflake) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Snowflake 运维与诊断工具")),
                     QStringLiteral("snowflakeToolsAction"), parent,
                     [profile, parent] { (new SnowflakeToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::DatabricksSql || driver == DatabaseKind::SparkSql ||
               driver == DatabaseKind::Hive || driver == DatabaseKind::Kyuubi ||
               driver == DatabaseKind::Impala) {
        addDbaAction(menu, quesail::trText(QStringLiteral("湖仓运维与诊断工具")),
                     QStringLiteral("lakehouseToolsAction"), parent,
                     [profile, parent] { (new LakehouseToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Trino || driver == DatabaseKind::PrestoSql ||
               driver == DatabaseKind::Dremio) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Trino / Presto / Dremio 运维工具")),
                     QStringLiteral("trinoToolsAction"), parent,
                     [profile, parent] { (new TrinoToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::BigQuery || driver == DatabaseKind::Redshift ||
               driver == DatabaseKind::Hologres) {
        addDbaAction(menu, quesail::trText(QStringLiteral("云数仓运维与诊断工具")),
                     QStringLiteral("cloudDwToolsAction"), parent,
                     [profile, parent] { (new CloudDwToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Databend || driver == DatabaseKind::Vertica ||
               driver == DatabaseKind::Teradata || driver == DatabaseKind::Exasol) {
        addDbaAction(menu, quesail::trText(QStringLiteral("分析数仓运维与诊断工具")),
                     QStringLiteral("analyticsDwToolsAction"), parent,
                     [profile, parent] { (new AnalyticsDwToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Tdengine) {
        addDbaAction(menu, quesail::trText(QStringLiteral("TDengine 运维与诊断工具")),
                     QStringLiteral("tdengineToolsAction"), parent,
                     [profile, parent] { (new TdengineToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::IoTDb || driver == DatabaseKind::InfluxDb ||
               driver == DatabaseKind::InfluxDb3 || driver == DatabaseKind::QuestDb ||
               driver == DatabaseKind::CnosDb || driver == DatabaseKind::VictoriaMetrics) {
        addDbaAction(menu, quesail::trText(QStringLiteral("时序数据库运维与诊断工具")),
                     QStringLiteral("timeSeriesToolsAction"), parent,
                     [profile, parent] { (new TimeSeriesToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::MongoDb || driver == DatabaseKind::DocumentDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("MongoDB 运维与诊断工具")),
                     QStringLiteral("mongoDbToolsAction"), parent,
                     [profile, parent] { (new MongoDbToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Elasticsearch || driver == DatabaseKind::OpenSearch ||
               driver == DatabaseKind::Easysearch || driver == DatabaseKind::Solr ||
               driver == DatabaseKind::Meilisearch) {
        addDbaAction(menu, quesail::trText(QStringLiteral("搜索引擎运维与诊断工具")),
                     QStringLiteral("searchToolsAction"), parent,
                     [profile, parent] { (new SearchToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::H2 || driver == DatabaseKind::H2Legacy ||
               driver == DatabaseKind::HsqlDb || driver == DatabaseKind::Derby) {
        addDbaAction(menu, quesail::trText(QStringLiteral("嵌入式 JVM 数据库工具")),
                     QStringLiteral("embeddedJvmToolsAction"), parent,
                     [profile, parent] { (new EmbeddedJvmToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::YashanDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("崖山 YashanDB 运维与诊断工具")),
                     QStringLiteral("yashanToolsAction"), parent,
                     [profile, parent] { (new YashanToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::GBase8a || driver == DatabaseKind::GBase8s ||
               driver == DatabaseKind::GBase8c) {
        addDbaAction(menu, quesail::trText(QStringLiteral("GBase 运维与诊断工具")),
                     QStringLiteral("gbaseToolsAction"), parent,
                     [profile, parent] { (new GbaseToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::HighGo || driver == DatabaseKind::Vastbase ||
               driver == DatabaseKind::UxDb || driver == DatabaseKind::IvorySql ||
               driver == DatabaseKind::Cloudberry || driver == DatabaseKind::OpenTenBase ||
               driver == DatabaseKind::Doltgres) {
        addDbaAction(menu, quesail::trText(QStringLiteral("扩展国产 PG 运维与诊断工具")),
                     QStringLiteral("cnPgExtToolsAction"), parent,
                     [profile, parent] { (new CnPgExtToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::PolarDbX || driver == DatabaseKind::PolarDbXStandard) {
        addDbaAction(menu, quesail::trText(QStringLiteral("分布式 MySQL 运维与诊断工具")),
                     QStringLiteral("distMysqlToolsAction"), parent,
                     [profile, parent] { (new DistMysqlToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Oscar || driver == DatabaseKind::SunDb ||
               driver == DatabaseKind::XuguDb || driver == DatabaseKind::Informix ||
               driver == DatabaseKind::Inceptor || driver == DatabaseKind::ArgoDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("国产企业与 Informix 运维工具")),
                     QStringLiteral("legacyCnToolsAction"), parent,
                     [profile, parent] { (new LegacyCnToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Milvus || driver == DatabaseKind::Qdrant) {
        const QString title = (driver == DatabaseKind::Qdrant)
                                  ? quesail::trText(QStringLiteral("Qdrant 向量库运维与诊断工具"))
                                  : quesail::trText(QStringLiteral("Milvus 向量库运维与诊断工具"));
        addDbaAction(menu, title, QStringLiteral("milvusToolsAction"), parent,
                     [profile, parent] { (new MilvusToolsDialog(profile, 0, {}, parent))->show(); });
    } else if (driver == DatabaseKind::DynamoDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("DynamoDB 运维与诊断工具")),
                     QStringLiteral("dynamoDbToolsAction"), parent,
                     [profile, parent] { (new DynamoDbToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::Neo4j || driver == DatabaseKind::NebulaGraph) {
        const QString title = (driver == DatabaseKind::NebulaGraph)
                                  ? quesail::trText(QStringLiteral("NebulaGraph 运维与诊断工具"))
                                  : quesail::trText(QStringLiteral("Neo4j 图数据库运维与诊断工具"));
        addDbaAction(menu, title, QStringLiteral("neo4jToolsAction"), parent,
                     [profile, parent] { (new Neo4jToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::HBase) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Apache HBase 运维与诊断工具")),
                     QStringLiteral("hbaseToolsAction"), parent,
                     [profile, parent] { (new HBaseToolsDialog(profile, parent))->show(); });
    } else if (driver == DatabaseKind::RisingWave || driver == DatabaseKind::Materialize) {
        const QString title = (driver == DatabaseKind::Materialize)
                                  ? quesail::trText(QStringLiteral("Materialize 流数据库运维工具"))
                                  : quesail::trText(QStringLiteral("RisingWave 流数据库运维工具"));
        addDbaAction(menu, title, QStringLiteral("risingWaveToolsAction"), parent,
                     [profile, parent] { (new RisingWaveToolsDialog(profile, parent))->show(); });
    } else if (isEtcd(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Etcd 配置与集群运维工具")),
                     QStringLiteral("etcdToolsAction"), parent,
                     [profile, parent] { (new EtcdToolsDialog(profile, parent, 0, profile.database))->show(); });
    } else if (driver == DatabaseKind::Nacos) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Nacos 配置与注册中心运维工具")),
                     QStringLiteral("nacosToolsAction"), parent,
                     [profile, parent] { (new NacosToolsDialog(profile, parent, 0, profile.database))->show(); });
    } else if (driver == DatabaseKind::Consul) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Consul 配置与服务网格运维工具")),
                     QStringLiteral("consulToolsAction"), parent,
                     [profile, parent] { (new ConsulToolsDialog(profile, parent, 0, profile.database))->show(); });
    } else if (driver == DatabaseKind::ZooKeeper) {
        addDbaAction(menu, quesail::trText(QStringLiteral("ZooKeeper 协调与诊断工具")),
                     QStringLiteral("zooKeeperToolsAction"), parent,
                     [profile, parent] { (new ZooKeeperToolsDialog(profile, parent, 0, profile.database))->show(); });
    } else if (driver == DatabaseKind::Apollo) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Apollo 配置中心与发布运维工具")),
                     QStringLiteral("apolloToolsAction"), parent,
                     [profile, parent] { (new ApolloToolsDialog(profile, parent, 0, profile.database))->show(); });
    }

    if (!isGaussFamilyEngine(driver) && supportsClusterBroadcast(driver)) {
        auto createDbaDialog = [driver, profile, parent]() -> QDialog * {
            if (driver == DatabaseKind::SQLServer) return new SqlServerToolsDialog(profile, parent);
            if (driver == DatabaseKind::Dameng) return new DamengToolsDialog(profile, parent);
            if (driver == DatabaseKind::Oracle) return new OracleToolsDialog(profile, parent);
            if (isPostgresDbaTarget(driver)) return new PostgresToolsDialog(profile, parent);
            if (driver == DatabaseKind::MariaDB) return new MariaDbToolsDialog(profile, profile.database, parent);
            if (driver == DatabaseKind::PolarDbX || driver == DatabaseKind::PolarDbXStandard ||
                driver == DatabaseKind::GoldenDb || driver == DatabaseKind::TdSql)
                return new DistMysqlToolsDialog(profile, parent);
            if (isMysqlDbaTarget(driver)) return new MysqlToolsDialog(profile, parent);
            if (driver == DatabaseKind::OceanBase || driver == DatabaseKind::OceanBaseOracle)
                return new OceanBaseToolsDialog(profile, parent);
            if (driver == DatabaseKind::TiDB) return new TidbToolsDialog(profile, parent);
            if (driver == DatabaseKind::Kingbase) return new CnPgToolsDialog(profile, parent);
            if (driver == DatabaseKind::ClickHouse) return new ClickHouseToolsDialog(profile, parent);
            if (driver == DatabaseKind::Doris || driver == DatabaseKind::StarRocks || driver == DatabaseKind::SelectDb)
                return new DorisToolsDialog(profile, parent);
            if (driver == DatabaseKind::CockroachDb || driver == DatabaseKind::YugabyteDb)
                return new NewSqlToolsDialog(profile, parent);
            if (driver == DatabaseKind::YashanDb) return new YashanToolsDialog(profile, parent);
            if (driver == DatabaseKind::Db2) return new Db2ToolsDialog(profile, parent);
            if (driver == DatabaseKind::SapHana) return new SapHanaToolsDialog(profile, parent);
            if (driver == DatabaseKind::Tdengine) return new TdengineToolsDialog(profile, parent);
            if (driver == DatabaseKind::Trino || driver == DatabaseKind::PrestoSql)
                return new TrinoToolsDialog(profile, parent);
            if (driver == DatabaseKind::RisingWave) return new RisingWaveToolsDialog(profile, parent);
            if (driver == DatabaseKind::GBase8c) return new GbaseToolsDialog(profile, parent);
            if (driver == DatabaseKind::HighGo || driver == DatabaseKind::Vastbase ||
                driver == DatabaseKind::UxDb || driver == DatabaseKind::IvorySql ||
                driver == DatabaseKind::Cloudberry || driver == DatabaseKind::OpenTenBase)
                return new CnPgExtToolsDialog(profile, parent);
            return nullptr;
        };
        if (clusterMonitorFamilyFor(driver)) {
            if (auto *act = addIconAction(*menu, Icon::Dashboard,
                                          quesail::trText(QStringLiteral("集群监控与资源")),
                                          parent, [driver, profile, parent, createDbaDialog] {
                                              if (driver == DatabaseKind::Kingbase) {
                                                  openCnPgToolsTarget(profile, parent, 4);
                                                  return;
                                              }
                                              if (auto *dlg = createDbaDialog()) {
                                                  selectDbaDialogPageByObjectName(dlg, QStringLiteral("clusterMonitorPage"));
                                                  dlg->show();
                                              }
                                          }))
                act->setObjectName(QStringLiteral("clusterMonitorAction"));
        }
        if (auto *act = addIconAction(*menu, Icon::Run,
                                      quesail::trText(QStringLiteral("集群 SQL 广播")),
                                      parent, [driver, profile, parent, createDbaDialog] {
                                          if (driver == DatabaseKind::Kingbase) {
                                              openCnPgToolsTarget(profile, parent, 5);
                                              return;
                                          }
                                          if (auto *dlg = createDbaDialog()) {
                                              selectDbaDialogPageByObjectName(dlg, QStringLiteral("clusterSqlBroadcastPage"));
                                              dlg->show();
                                          }
                                      }))
            act->setObjectName(QStringLiteral("clusterBroadcastAction"));
    }

    if (supportsDbaTelemetry(driver)) {
        menu->addSeparator();
        QAction *monAction = addIconAction(*menu, Icon::Dashboard,
                                           quesail::trText(QStringLiteral("实时性能监控大盘")),
                                           parent,
                                           [profile, parent] {
                                               if (auto *mainWin = parent ? qobject_cast<MainWindow *>(parent->window()) : nullptr) {
                                                   openDbaLiveMonitorPane(mainWin, profile);
                                                   return;
                                               }
                                               (new DbaLiveMonitorDialog(profile, parent))->show();
                                           });
        if (monAction)
            monAction->setObjectName(QStringLiteral("dbaLiveMonitorAction"));
        QAction *repAction = addIconAction(*menu, Icon::Document,
                                           quesail::trText(QStringLiteral("一键运维体检报告")),
                                           parent,
                                           [profile, parent] {
                                               if (auto *mainWin = parent ? qobject_cast<MainWindow *>(parent->window()) : nullptr) {
                                                   openDbaHealthReportPane(mainWin, profile);
                                                   return;
                                               }
                                               (new DbaHealthReportDialog(profile, parent))->show();
                                           });
        if (repAction)
            repAction->setObjectName(QStringLiteral("dbaHealthReportAction"));
    }
}

void openClusterMonitorForProfile(const ConnectionProfile &profile, QWidget *parent) {
    const DatabaseKind driver = profile.driver;
    if (isGaussFamilyEngine(driver) || driver == DatabaseKind::Kingbase) {
        openCnPgToolsTarget(profile, parent, 4);
        return;
    }
    QDialog *dlg = nullptr;
    if (driver == DatabaseKind::SQLServer) dlg = new SqlServerToolsDialog(profile, parent);
    else if (driver == DatabaseKind::Dameng) dlg = new DamengToolsDialog(profile, parent);
    else if (driver == DatabaseKind::Oracle) dlg = new OracleToolsDialog(profile, parent);
    else if (isPostgresDbaTarget(driver)) dlg = new PostgresToolsDialog(profile, parent);
    else if (driver == DatabaseKind::MariaDB) dlg = new MariaDbToolsDialog(profile, profile.database, parent);
    else if (driver == DatabaseKind::PolarDbX || driver == DatabaseKind::PolarDbXStandard ||
             driver == DatabaseKind::GoldenDb || driver == DatabaseKind::TdSql)
        dlg = new DistMysqlToolsDialog(profile, parent);
    else if (isMysqlDbaTarget(driver)) dlg = new MysqlToolsDialog(profile, parent);
    else if (driver == DatabaseKind::OceanBase || driver == DatabaseKind::OceanBaseOracle)
        dlg = new OceanBaseToolsDialog(profile, parent);
    else if (driver == DatabaseKind::TiDB) dlg = new TidbToolsDialog(profile, parent);
    else if (driver == DatabaseKind::Kingbase) dlg = new CnPgToolsDialog(profile, parent);
    else if (driver == DatabaseKind::ClickHouse) dlg = new ClickHouseToolsDialog(profile, parent);
    else if (driver == DatabaseKind::Doris || driver == DatabaseKind::StarRocks || driver == DatabaseKind::SelectDb)
        dlg = new DorisToolsDialog(profile, parent);
    else if (driver == DatabaseKind::CockroachDb || driver == DatabaseKind::YugabyteDb)
        dlg = new NewSqlToolsDialog(profile, parent);
    else if (driver == DatabaseKind::YashanDb) dlg = new YashanToolsDialog(profile, parent);
    else if (driver == DatabaseKind::Db2) dlg = new Db2ToolsDialog(profile, parent);
    else if (driver == DatabaseKind::SapHana) dlg = new SapHanaToolsDialog(profile, parent);
    else if (driver == DatabaseKind::Tdengine) dlg = new TdengineToolsDialog(profile, parent);
    else if (driver == DatabaseKind::Trino || driver == DatabaseKind::PrestoSql)
        dlg = new TrinoToolsDialog(profile, parent);
    else if (driver == DatabaseKind::RisingWave) dlg = new RisingWaveToolsDialog(profile, parent);
    else if (driver == DatabaseKind::GBase8c) dlg = new GbaseToolsDialog(profile, parent);
    else if (driver == DatabaseKind::HighGo || driver == DatabaseKind::Vastbase ||
             driver == DatabaseKind::UxDb || driver == DatabaseKind::IvorySql ||
             driver == DatabaseKind::Cloudberry || driver == DatabaseKind::OpenTenBase)
        dlg = new CnPgExtToolsDialog(profile, parent);
    if (dlg) {
        selectDbaDialogPageByObjectName(dlg, QStringLiteral("clusterMonitorPage"));
        dlg->show();
    }
}

bool attachDbaToolsSubmenu(QMenu *parentMenu, const ConnectionProfile &profile, QWidget *parent) {
    if (!parentMenu)
        return false;
    QMenu probe;
    attachDbaToolsMenuActions(&probe, profile, parent);
    if (probe.actions().isEmpty())
        return false;
    QMenu *submenu = addIconMenu(*parentMenu, Icon::Settings, quesail::trText(QStringLiteral("运维与诊断")));
    if (!submenu)
        return false;
    submenu->setObjectName(QStringLiteral("contextDbaToolsMenu"));
    attachDbaToolsMenuActions(submenu, profile, parent);
    return true;
}

void attachExtendedDbaNodeActions(
    QMenu *menu,
    const ConnectionProfile &profile,
    const QString &nodeKind,
    const QString &objectName,
    const QString &schemaName,
    QWidget *parent,
    const std::function<void(const QString &title, const QString &sql)> &openInQueryTab) {
    if (!menu)
        return;
    const DatabaseKind d = profile.driver;
    if (nodeKind == QLatin1String("table") && !objectName.trimmed().isEmpty() && openInQueryTab &&
        !isCqlFamily(d) && supportsDataBrowsing(d)) {
        QMenu *existingGen = menu->findChild<QMenu *>(QStringLiteral("contextGenerateSql"));
        QMenu *tplMenu = nullptr;
        if (existingGen) {
            existingGen->addSeparator();
            tplMenu = addIconMenu(*existingGen, Icon::Query, quesail::trText(QStringLiteral("进阶 CRUD 模板")));
        } else {
            menu->addSeparator();
            tplMenu = addIconMenu(*menu, Icon::Query, quesail::trText(QStringLiteral("生成 SQL 模板")));
        }
        if (tplMenu) {
            tplMenu->setObjectName(QStringLiteral("contextTableCrudTemplatesMenu"));
            TableDefinition def;
            def.node.kind = QStringLiteral("table");
            def.node.schema = schemaName;
            def.node.object = objectName;
            def.node.name = objectName;
            def.node.database = profile.database;
            const auto addTpl = [&](TableCrudTemplateKind k, const QString &objName) {
                addScriptAction(tplMenu, Icon::Query, tableCrudTemplateLabel(k), objName, parent,
                                [def, d, k] { return buildTableCrudTemplateSql(def, d, k); },
                                openInQueryTab);
            };
            addTpl(TableCrudTemplateKind::SelectExplicit, QStringLiteral("contextCrudSelect"));
            addTpl(TableCrudTemplateKind::InsertNamed, QStringLiteral("contextCrudInsert"));
            addTpl(TableCrudTemplateKind::UpdateByPk, QStringLiteral("contextCrudUpdate"));
            addTpl(TableCrudTemplateKind::DeleteByPk, QStringLiteral("contextCrudDelete"));
            addTpl(TableCrudTemplateKind::UpsertMerge, QStringLiteral("contextCrudUpsert"));
            addTpl(TableCrudTemplateKind::SelectCountGroupBy, QStringLiteral("contextCrudGroupCount"));
        }
    }
    if (isCqlFamily(d)) {
        if (nodeKind == QLatin1String("types")) {
            menu->addSeparator();
            addDbaAction(menu, quesail::trText(QStringLiteral("管理用户自定义类型 (UDT)")),
                         QStringLiteral("contextManageCqlUdts"), parent,
                         [profile, parent, schemaName] {
                             (new CassandraToolsDialog(profile, parent, 3, schemaName))->show();
                         });
        } else if ((nodeKind == QLatin1String("type") || nodeKind == QLatin1String("function") ||
                    nodeKind == QLatin1String("aggregate")) && !objectName.trimmed().isEmpty()) {
            menu->addSeparator();
            addScriptAction(menu, Icon::Remove, quesail::trText(QStringLiteral("生成 DROP 脚本")),
                            QStringLiteral("contextDropCqlObjectScript"), parent,
                            [nodeKind, schemaName, objectName] {
                                return buildCassandraDropObjectSql(nodeKind, schemaName, objectName);
                            },
                            openInQueryTab);
        }
        return;
    }
    if ((d == DatabaseKind::Milvus || d == DatabaseKind::Qdrant) &&
        nodeKind == QLatin1String("vectorCollection") && !objectName.trimmed().isEmpty()) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("向量检索与集合运维")),
                     QStringLiteral("contextVectorCollectionTools"), parent,
                     [profile, parent, objectName] {
                         (new MilvusToolsDialog(profile, 1, objectName, parent))->show();
                     });
        return;
    }
    if (d == DatabaseKind::DynamoDb &&
        nodeKind == QLatin1String("dynamoTable") && !objectName.trimmed().isEmpty()) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("DynamoDB 表与容量运维")),
                     QStringLiteral("contextDynamoTableTools"), parent,
                     [profile, parent, objectName] {
                         (new DynamoDbToolsDialog(profile, parent, 0, objectName))->show();
                     });
        return;
    }
    if (d == DatabaseKind::HBase &&
        nodeKind == QLatin1String("hbaseTable") && !objectName.trimmed().isEmpty()) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("HBase 扫描与列族运维")),
                     QStringLiteral("contextHBaseTableTools"), parent,
                     [profile, parent, objectName] {
                         (new HBaseToolsDialog(profile, parent, 1, objectName))->show();
                     });
        return;
    }
    if ((d == DatabaseKind::RisingWave || d == DatabaseKind::Materialize) &&
        (nodeKind == QLatin1String("streamSource") || nodeKind == QLatin1String("streamSink") ||
         nodeKind == QLatin1String("materializedView")) && !objectName.trimmed().isEmpty()) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("流式血缘与并行度运维")),
                     QStringLiteral("contextRisingWaveObjectTools"), parent,
                     [profile, parent, objectName] {
                         (new RisingWaveToolsDialog(profile, parent, 0, objectName))->show();
                     });
        return;
    }
    if ((d == DatabaseKind::Neo4j || d == DatabaseKind::NebulaGraph) &&
        (nodeKind == QLatin1String("label") || nodeKind == QLatin1String("database"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("图 Schema 与运维诊断")),
                     QStringLiteral("contextNeo4jSchemaTools"), parent,
                     [profile, parent, objectName] {
                         (new Neo4jToolsDialog(profile, parent, 0, objectName))->show();
                     });
        return;
    }
    if (isEtcd(d) && (nodeKind == QLatin1String("etcdKey") || nodeKind == QLatin1String("etcdPrefix"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("Etcd 快照 Diff 与集群运维")),
                     QStringLiteral("contextEtcdTools"), parent,
                     [profile, parent, objectName] {
                         (new EtcdToolsDialog(profile, parent, 0, objectName))->show();
                     });
        return;
    }
    if (d == DatabaseKind::Nacos &&
        (nodeKind == QLatin1String("nacosNamespace") || nodeKind == QLatin1String("nacosConfig"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("Nacos 跨环境 Diff 与运维")),
                     QStringLiteral("contextNacosTools"), parent,
                     [profile, parent, schemaName, objectName] {
                         (new NacosToolsDialog(profile, parent, 0, schemaName, objectName))->show();
                     });
        return;
    }
    if (d == DatabaseKind::Consul &&
        (nodeKind == QLatin1String("consulKeys") || nodeKind == QLatin1String("consulPrefix") ||
         nodeKind == QLatin1String("consulKey"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("Consul 快照 Diff 与集群运维")),
                     QStringLiteral("contextConsulTools"), parent,
                     [profile, parent, objectName] {
                         (new ConsulToolsDialog(profile, parent, 0, objectName))->show();
                     });
        return;
    }
    if (d == DatabaseKind::ZooKeeper && nodeKind == QLatin1String("zooNode")) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("ZooKeeper 锁排查与 ACL 运维")),
                     QStringLiteral("contextZooKeeperTools"), parent,
                     [profile, parent, objectName] {
                         (new ZooKeeperToolsDialog(profile, parent, 0, objectName))->show();
                     });
        return;
    }
    if (d == DatabaseKind::Apollo &&
        (nodeKind == QLatin1String("apolloApp") || nodeKind == QLatin1String("apolloNamespace") ||
         nodeKind == QLatin1String("apolloItem"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("Apollo 草稿 Diff 与发布运维")),
                     QStringLiteral("contextApolloTools"), parent,
                     [profile, parent, schemaName, objectName] {
                         (new ApolloToolsDialog(profile, parent, 0, schemaName, objectName))->show();
                     });
        return;
    }
    const bool isLinkedFolder = (nodeKind == QLatin1String("linkedServers") && d == DatabaseKind::SQLServer);
    const bool isLinkedItem = (nodeKind == QLatin1String("linkedServer") && d == DatabaseKind::SQLServer);
    const bool isDbLinkFolder = (nodeKind == QLatin1String("dbLinks") && (d == DatabaseKind::Oracle || d == DatabaseKind::Dameng));
    const bool isDbLinkItem = (nodeKind == QLatin1String("dbLink") && (d == DatabaseKind::Oracle || d == DatabaseKind::Dameng));
    const bool isDirFolder = (nodeKind == QLatin1String("directories") && (d == DatabaseKind::Oracle || d == DatabaseKind::Dameng));
    const bool isDirItem = (nodeKind == QLatin1String("directory") && (d == DatabaseKind::Oracle || d == DatabaseKind::Dameng));
    const bool isRecycleFolder = (nodeKind == QLatin1String("recycleBin") && d == DatabaseKind::Oracle);
    const bool isRecycleItem = (nodeKind == QLatin1String("recycleBinItem") && d == DatabaseKind::Oracle);

    if (!isLinkedFolder && !isLinkedItem && !isDbLinkFolder && !isDbLinkItem &&
        !isDirFolder && !isDirItem && !isRecycleFolder && !isRecycleItem) {
        return;
    }

    menu->addSeparator();
    const bool isPublic = (schemaName.compare(QStringLiteral("PUBLIC"), Qt::CaseInsensitive) == 0);

    if (isLinkedItem && !objectName.trimmed().isEmpty()) {
        addScriptAction(menu, Icon::Run, quesail::trText(QStringLiteral("测试链接服务器")),
                        QStringLiteral("contextTestLinkedServer"), parent,
                        [objectName] { return buildSqlServerTestLinkedServerSql(objectName); },
                        openInQueryTab);
        addScriptAction(menu, Icon::Remove, quesail::trText(QStringLiteral("删除链接服务器脚本")),
                        QStringLiteral("contextDropLinkedServerScript"), parent,
                        [objectName] { return buildSqlServerDropLinkedServerSql(objectName, true); },
                        openInQueryTab);
    } else if (isRecycleItem && !objectName.trimmed().isEmpty()) {
        addScriptAction(menu, Icon::Refresh, quesail::trText(QStringLiteral("闪回恢复表脚本")),
                        QStringLiteral("contextFlashbackRecycleItem"), parent,
                        [objectName] { return buildOracleFlashbackDropSql(objectName); },
                        openInQueryTab);
        addScriptAction(menu, Icon::Remove, quesail::trText(QStringLiteral("永久清除对象脚本")),
                        QStringLiteral("contextPurgeRecycleItem"), parent,
                        [objectName] { return buildOraclePurgeObjectSql(objectName); },
                        openInQueryTab);
    } else if (isDbLinkItem && !objectName.trimmed().isEmpty()) {
        addScriptAction(menu, Icon::Remove, quesail::trText(QStringLiteral("删除 DB Link 脚本")),
                        QStringLiteral("contextDropDbLinkScript"), parent,
                        [d, objectName, isPublic] {
                            return d == DatabaseKind::Oracle
                                       ? buildOracleDropDbLinkSql(objectName, isPublic)
                                       : buildDamengDropDbLinkSql(objectName, isPublic);
                        },
                        openInQueryTab);
    } else if (isDirItem && !objectName.trimmed().isEmpty()) {
        addScriptAction(menu, Icon::Remove, quesail::trText(QStringLiteral("删除目录脚本")),
                        QStringLiteral("contextDropDirectoryScript"), parent,
                        [d, objectName] {
                            return d == DatabaseKind::Oracle
                                       ? buildOracleDropDirectorySql(objectName)
                                       : buildDamengDropDirectorySql(objectName);
                        },
                        openInQueryTab);
    }

    const QString openLabel = (d == DatabaseKind::SQLServer)
                                  ? quesail::trText(QStringLiteral("打开 SQL Server 运维工具"))
                                  : (d == DatabaseKind::Dameng)
                                        ? quesail::trText(QStringLiteral("打开达梦运维工具"))
                                        : quesail::trText(QStringLiteral("打开 Oracle 运维工具"));
    addDbaAction(menu, openLabel, QStringLiteral("contextOpenDbaTools"), parent,
                 [profile, parent] { openDbaDialogForProfile(profile, parent); });
}

void openCnPgToolsTarget(const ConnectionProfile &profile, QWidget *parent, int initialPage = 0) {
    if (auto *mainWin = parent ? qobject_cast<MainWindow *>(parent->window()) : nullptr) {
        openCnPgToolsPane(mainWin, profile, initialPage);
        return;
    }
    auto *dlg = new CnPgToolsDialog(profile, parent);
    if (initialPage >= 0)
        dlg->switchToPage(initialPage);
    dlg->show();
}

} // namespace quesail::ui

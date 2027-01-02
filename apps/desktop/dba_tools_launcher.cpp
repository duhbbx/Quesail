// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_tools_launcher.hpp"
#include "cn_pg_tools_pane.hpp"
#include "dba_health_report_pane.hpp"
#include "dba_live_monitor_pane.hpp"
#include "dba_tools_host_pane.hpp"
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

void openDbaToolTarget(const ConnectionProfile &profile,
                       QWidget *parent,
                       const QString &toolKey,
                       const std::function<QDialog *(QWidget *)> &factory,
                       const QString &initialPageObjectName = {},
                       const QString &customTitle = {}) {
    if (auto *mainWin = parent ? qobject_cast<MainWindow *>(parent->window()) : nullptr) {
        openDbaToolsHostPane(mainWin, profile, toolKey, customTitle, factory, initialPageObjectName);
        return;
    }
    if (QDialog *dlg = factory ? factory(parent) : nullptr) {
        if (!initialPageObjectName.isEmpty())
            selectDbaDialogPageByObjectName(dlg, initialPageObjectName);
        dlg->show();
    }
}

void openDbaDialogForProfile(const ConnectionProfile &profile, QWidget *parent) {
    switch (profile.driver) {
    case DatabaseKind::SQLServer:
        openDbaToolTarget(profile, parent, QStringLiteral("sqlServer"),
                          [profile](QWidget *p) { return new SqlServerToolsDialog(profile, p); });
        break;
    case DatabaseKind::Dameng:
        openDbaToolTarget(profile, parent, QStringLiteral("dameng"),
                          [profile](QWidget *p) { return new DamengToolsDialog(profile, p); });
        break;
    case DatabaseKind::Oracle:
        openDbaToolTarget(profile, parent, QStringLiteral("oracle"),
                          [profile](QWidget *p) { return new OracleToolsDialog(profile, p); });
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

struct ClusterDbaSpec {
    QString toolKey;
    std::function<QDialog *(QWidget *)> factory;
};

ClusterDbaSpec resolveClusterDbaSpec(DatabaseKind driver, const ConnectionProfile &profile) {
    auto spec = [](const char *key, std::function<QDialog *(QWidget *)> f) {
        return ClusterDbaSpec{QLatin1String(key), std::move(f)};
    };
    if (driver == DatabaseKind::SQLServer) return spec("sqlServer", [profile](QWidget *p) { return new SqlServerToolsDialog(profile, p); });
    if (driver == DatabaseKind::Dameng) return spec("dameng", [profile](QWidget *p) { return new DamengToolsDialog(profile, p); });
    if (driver == DatabaseKind::Oracle) return spec("oracle", [profile](QWidget *p) { return new OracleToolsDialog(profile, p); });
    if (isPostgresDbaTarget(driver)) return spec("postgres", [profile](QWidget *p) { return new PostgresToolsDialog(profile, p); });
    if (driver == DatabaseKind::MariaDB) return spec("mariadb", [profile](QWidget *p) { return new MariaDbToolsDialog(profile, profile.database, p); });
    if (driver == DatabaseKind::PolarDbX || driver == DatabaseKind::PolarDbXStandard || // longtail-ok: relocated existing cluster DBA routing
        driver == DatabaseKind::GoldenDb || driver == DatabaseKind::TdSql) // longtail-ok: relocated existing cluster DBA routing
        return spec("distMysql", [profile](QWidget *p) { return new DistMysqlToolsDialog(profile, p); });
    if (isMysqlDbaTarget(driver)) return spec("mysql", [profile](QWidget *p) { return new MysqlToolsDialog(profile, p); });
    if (driver == DatabaseKind::OceanBase || driver == DatabaseKind::OceanBaseOracle)
        return spec("oceanBase", [profile](QWidget *p) { return new OceanBaseToolsDialog(profile, p); });
    if (driver == DatabaseKind::TiDB) return spec("tidb", [profile](QWidget *p) { return new TidbToolsDialog(profile, p); });
    if (driver == DatabaseKind::ClickHouse) return spec("clickHouse", [profile](QWidget *p) { return new ClickHouseToolsDialog(profile, p); });
    if (driver == DatabaseKind::Doris || driver == DatabaseKind::StarRocks || driver == DatabaseKind::SelectDb) // longtail-ok: relocated existing cluster DBA routing
        return spec("doris", [profile](QWidget *p) { return new DorisToolsDialog(profile, p); });
    if (driver == DatabaseKind::CockroachDb || driver == DatabaseKind::YugabyteDb) // longtail-ok: relocated existing cluster DBA routing
        return spec("newSql", [profile](QWidget *p) { return new NewSqlToolsDialog(profile, p); });
    if (driver == DatabaseKind::YashanDb) return spec("yashan", [profile](QWidget *p) { return new YashanToolsDialog(profile, p); }); // longtail-ok: relocated existing cluster DBA routing
    if (driver == DatabaseKind::Db2) return spec("db2", [profile](QWidget *p) { return new Db2ToolsDialog(profile, p); });
    if (driver == DatabaseKind::SapHana) return spec("sapHana", [profile](QWidget *p) { return new SapHanaToolsDialog(profile, p); }); // longtail-ok: relocated existing cluster DBA routing
    if (driver == DatabaseKind::Tdengine) return spec("tdengine", [profile](QWidget *p) { return new TdengineToolsDialog(profile, p); }); // longtail-ok: relocated existing cluster DBA routing
    if (driver == DatabaseKind::Trino || driver == DatabaseKind::PrestoSql) // longtail-ok: relocated existing cluster DBA routing
        return spec("trino", [profile](QWidget *p) { return new TrinoToolsDialog(profile, p); });
    if (driver == DatabaseKind::RisingWave) return spec("risingWave", [profile](QWidget *p) { return new RisingWaveToolsDialog(profile, p); }); // longtail-ok: relocated existing cluster DBA routing
    if (driver == DatabaseKind::GBase8c) return spec("gbase", [profile](QWidget *p) { return new GbaseToolsDialog(profile, p); }); // longtail-ok: relocated existing cluster DBA routing
    if (driver == DatabaseKind::HighGo || driver == DatabaseKind::Vastbase || // longtail-ok: relocated existing cluster DBA routing
        driver == DatabaseKind::UxDb || driver == DatabaseKind::IvorySql || // longtail-ok: relocated existing cluster DBA routing
        driver == DatabaseKind::Cloudberry || driver == DatabaseKind::OpenTenBase) // longtail-ok: relocated existing cluster DBA routing
        return spec("cnPgExt", [profile](QWidget *p) { return new CnPgExtToolsDialog(profile, p); });
    return {};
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
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("firebird"), [profile](QWidget *p) { return new FirebirdToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::SQLite) {
        addDbaAction(menu, quesail::trText(QStringLiteral("SQLite 运维与诊断工具")),
                     QStringLiteral("sqliteToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("sqlite"), [profile](QWidget *p) { return new SqliteToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::DuckDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("DuckDB 运维与诊断工具")),
                     QStringLiteral("duckDbToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("duckDb"), [profile](QWidget *p) { return new DuckDbToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::SQLServer) {
        addDbaAction(menu, quesail::trText(QStringLiteral("SQL Server 运维与诊断工具")),
                     QStringLiteral("sqlServerToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("sqlServer"), [profile](QWidget *p) { return new SqlServerToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Dameng) {
        addDbaAction(menu, quesail::trText(QStringLiteral("达梦运维与诊断工具")),
                     QStringLiteral("damengToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("dameng"), [profile](QWidget *p) { return new DamengToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Oracle) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Oracle 运维与诊断工具")),
                     QStringLiteral("oracleToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("oracle"), [profile](QWidget *p) { return new OracleToolsDialog(profile, p); }); });
    } else if (isPostgresDbaTarget(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("PostgreSQL 运维与诊断工具")),
                     QStringLiteral("postgresToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("postgres"), [profile](QWidget *p) { return new PostgresToolsDialog(profile, p); }); });
    } else if (isMysqlDbaTarget(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("MySQL / MariaDB 运维与诊断工具")),
                     QStringLiteral("mysqlToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("mysql"), [profile](QWidget *p) { return new MysqlToolsDialog(profile, p); }); });
        if (driver == DatabaseKind::MariaDB) {
            addDbaAction(menu, quesail::trText(QStringLiteral("MariaDB 运维与诊断工具")),
                         QStringLiteral("mariaDbToolsAction"), parent,
                         [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("mariadb"), [profile](QWidget *p) { return new MariaDbToolsDialog(profile, profile.database, p); }); });
        } else if (driver == DatabaseKind::GoldenDb || driver == DatabaseKind::TdSql) {
            addDbaAction(menu, quesail::trText(QStringLiteral("分布式 MySQL 运维与诊断工具")),
                         QStringLiteral("distMysqlToolsAction"), parent,
                         [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("distMysql"), [profile](QWidget *p) { return new DistMysqlToolsDialog(profile, p); }); });
        }
    } else if (driver == DatabaseKind::OceanBase || driver == DatabaseKind::OceanBaseOracle) {
        addDbaAction(menu, quesail::trText(QStringLiteral("OceanBase 运维与诊断工具")),
                     QStringLiteral("oceanBaseToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("oceanBase"), [profile](QWidget *p) { return new OceanBaseToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::TiDB) {
        addDbaAction(menu, quesail::trText(QStringLiteral("TiDB 运维与诊断工具")),
                     QStringLiteral("tidbToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("tidb"), [profile](QWidget *p) { return new TidbToolsDialog(profile, p); }); });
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
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("cassandra"), [profile](QWidget *p) { return new CassandraToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::ClickHouse) {
        addDbaAction(menu, quesail::trText(QStringLiteral("ClickHouse 运维与诊断工具")),
                     QStringLiteral("clickHouseToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("clickHouse"), [profile](QWidget *p) { return new ClickHouseToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Doris || driver == DatabaseKind::StarRocks || driver == DatabaseKind::SelectDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Doris / StarRocks 运维与诊断工具")),
                     QStringLiteral("dorisToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("doris"), [profile](QWidget *p) { return new DorisToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Db2) {
        addDbaAction(menu, quesail::trText(QStringLiteral("IBM Db2 运维与诊断工具")),
                     QStringLiteral("db2ToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("db2"), [profile](QWidget *p) { return new Db2ToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::SapHana) {
        addDbaAction(menu, quesail::trText(QStringLiteral("SAP HANA 运维与诊断工具")),
                     QStringLiteral("sapHanaToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("sapHana"), [profile](QWidget *p) { return new SapHanaToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::CockroachDb || driver == DatabaseKind::YugabyteDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("NewSQL 运维与诊断工具")),
                     QStringLiteral("newSqlToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("newSql"), [profile](QWidget *p) { return new NewSqlToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Snowflake) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Snowflake 运维与诊断工具")),
                     QStringLiteral("snowflakeToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("snowflake"), [profile](QWidget *p) { return new SnowflakeToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::DatabricksSql || driver == DatabaseKind::SparkSql ||
               driver == DatabaseKind::Hive || driver == DatabaseKind::Kyuubi ||
               driver == DatabaseKind::Impala) {
        addDbaAction(menu, quesail::trText(QStringLiteral("湖仓运维与诊断工具")),
                     QStringLiteral("lakehouseToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("lakehouse"), [profile](QWidget *p) { return new LakehouseToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Trino || driver == DatabaseKind::PrestoSql ||
               driver == DatabaseKind::Dremio) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Trino / Presto / Dremio 运维工具")),
                     QStringLiteral("trinoToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("trino"), [profile](QWidget *p) { return new TrinoToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::BigQuery || driver == DatabaseKind::Redshift ||
               driver == DatabaseKind::Hologres) {
        addDbaAction(menu, quesail::trText(QStringLiteral("云数仓运维与诊断工具")),
                     QStringLiteral("cloudDwToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("cloudDw"), [profile](QWidget *p) { return new CloudDwToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Databend || driver == DatabaseKind::Vertica ||
               driver == DatabaseKind::Teradata || driver == DatabaseKind::Exasol) {
        addDbaAction(menu, quesail::trText(QStringLiteral("分析数仓运维与诊断工具")),
                     QStringLiteral("analyticsDwToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("analyticsDw"), [profile](QWidget *p) { return new AnalyticsDwToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Tdengine) {
        addDbaAction(menu, quesail::trText(QStringLiteral("TDengine 运维与诊断工具")),
                     QStringLiteral("tdengineToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("tdengine"), [profile](QWidget *p) { return new TdengineToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::IoTDb || driver == DatabaseKind::InfluxDb ||
               driver == DatabaseKind::InfluxDb3 || driver == DatabaseKind::QuestDb ||
               driver == DatabaseKind::CnosDb || driver == DatabaseKind::VictoriaMetrics) {
        addDbaAction(menu, quesail::trText(QStringLiteral("时序数据库运维与诊断工具")),
                     QStringLiteral("timeSeriesToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("timeSeries"), [profile](QWidget *p) { return new TimeSeriesToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::MongoDb || driver == DatabaseKind::DocumentDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("MongoDB 运维与诊断工具")),
                     QStringLiteral("mongoDbToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("mongoDb"), [profile](QWidget *p) { return new MongoDbToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Elasticsearch || driver == DatabaseKind::OpenSearch ||
               driver == DatabaseKind::Easysearch || driver == DatabaseKind::Solr ||
               driver == DatabaseKind::Meilisearch) {
        addDbaAction(menu, quesail::trText(QStringLiteral("搜索引擎运维与诊断工具")),
                     QStringLiteral("searchToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("search"), [profile](QWidget *p) { return new SearchToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::H2 || driver == DatabaseKind::H2Legacy ||
               driver == DatabaseKind::HsqlDb || driver == DatabaseKind::Derby) {
        addDbaAction(menu, quesail::trText(QStringLiteral("嵌入式 JVM 数据库工具")),
                     QStringLiteral("embeddedJvmToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("embeddedJvm"), [profile](QWidget *p) { return new EmbeddedJvmToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::YashanDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("崖山 YashanDB 运维与诊断工具")),
                     QStringLiteral("yashanToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("yashan"), [profile](QWidget *p) { return new YashanToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::GBase8a || driver == DatabaseKind::GBase8s ||
               driver == DatabaseKind::GBase8c) {
        addDbaAction(menu, quesail::trText(QStringLiteral("GBase 运维与诊断工具")),
                     QStringLiteral("gbaseToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("gbase"), [profile](QWidget *p) { return new GbaseToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::HighGo || driver == DatabaseKind::Vastbase ||
               driver == DatabaseKind::UxDb || driver == DatabaseKind::IvorySql ||
               driver == DatabaseKind::Cloudberry || driver == DatabaseKind::OpenTenBase ||
               driver == DatabaseKind::Doltgres) {
        addDbaAction(menu, quesail::trText(QStringLiteral("扩展国产 PG 运维与诊断工具")),
                     QStringLiteral("cnPgExtToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("cnPgExt"), [profile](QWidget *p) { return new CnPgExtToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::PolarDbX || driver == DatabaseKind::PolarDbXStandard) {
        addDbaAction(menu, quesail::trText(QStringLiteral("分布式 MySQL 运维与诊断工具")),
                     QStringLiteral("distMysqlToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("distMysql"), [profile](QWidget *p) { return new DistMysqlToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Oscar || driver == DatabaseKind::SunDb ||
               driver == DatabaseKind::XuguDb || driver == DatabaseKind::Informix ||
               driver == DatabaseKind::Inceptor || driver == DatabaseKind::ArgoDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("国产企业与 Informix 运维工具")),
                     QStringLiteral("legacyCnToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("legacyCn"), [profile](QWidget *p) { return new LegacyCnToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Milvus || driver == DatabaseKind::Qdrant) {
        const QString title = (driver == DatabaseKind::Qdrant)
                                  ? quesail::trText(QStringLiteral("Qdrant 向量库运维与诊断工具"))
                                  : quesail::trText(QStringLiteral("Milvus 向量库运维与诊断工具"));
        addDbaAction(menu, title, QStringLiteral("milvusToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("milvus"), [profile](QWidget *p) { return new MilvusToolsDialog(profile, 0, {}, p); }); });
    } else if (driver == DatabaseKind::DynamoDb) {
        addDbaAction(menu, quesail::trText(QStringLiteral("DynamoDB 运维与诊断工具")),
                     QStringLiteral("dynamoDbToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("dynamoDb"), [profile](QWidget *p) { return new DynamoDbToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::Neo4j || driver == DatabaseKind::NebulaGraph) {
        const QString title = (driver == DatabaseKind::NebulaGraph)
                                  ? quesail::trText(QStringLiteral("NebulaGraph 运维与诊断工具"))
                                  : quesail::trText(QStringLiteral("Neo4j 图数据库运维与诊断工具"));
        addDbaAction(menu, title, QStringLiteral("neo4jToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("neo4j"), [profile](QWidget *p) { return new Neo4jToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::HBase) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Apache HBase 运维与诊断工具")),
                     QStringLiteral("hbaseToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("hbase"), [profile](QWidget *p) { return new HBaseToolsDialog(profile, p); }); });
    } else if (driver == DatabaseKind::RisingWave || driver == DatabaseKind::Materialize) {
        const QString title = (driver == DatabaseKind::Materialize)
                                  ? quesail::trText(QStringLiteral("Materialize 流数据库运维工具"))
                                  : quesail::trText(QStringLiteral("RisingWave 流数据库运维工具"));
        addDbaAction(menu, title, QStringLiteral("risingWaveToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("risingWave"), [profile](QWidget *p) { return new RisingWaveToolsDialog(profile, p); }); });
    } else if (isEtcd(driver)) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Etcd 配置与集群运维工具")),
                     QStringLiteral("etcdToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("etcd"), [profile](QWidget *p) { return new EtcdToolsDialog(profile, p, 0, profile.database); }); });
    } else if (driver == DatabaseKind::Nacos) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Nacos 配置与注册中心运维工具")),
                     QStringLiteral("nacosToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("nacos"), [profile](QWidget *p) { return new NacosToolsDialog(profile, p, 0, profile.database); }); });
    } else if (driver == DatabaseKind::Consul) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Consul 配置与服务网格运维工具")),
                     QStringLiteral("consulToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("consul"), [profile](QWidget *p) { return new ConsulToolsDialog(profile, p, 0, profile.database); }); });
    } else if (driver == DatabaseKind::ZooKeeper) {
        addDbaAction(menu, quesail::trText(QStringLiteral("ZooKeeper 协调与诊断工具")),
                     QStringLiteral("zooKeeperToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("zooKeeper"), [profile](QWidget *p) { return new ZooKeeperToolsDialog(profile, p, 0, profile.database); }); });
    } else if (driver == DatabaseKind::Apollo) {
        addDbaAction(menu, quesail::trText(QStringLiteral("Apollo 配置中心与发布运维工具")),
                     QStringLiteral("apolloToolsAction"), parent,
                     [profile, parent] { openDbaToolTarget(profile, parent, QStringLiteral("apollo"), [profile](QWidget *p) { return new ApolloToolsDialog(profile, p, 0, profile.database); }); });
    }

    if (!isGaussFamilyEngine(driver) && supportsClusterBroadcast(driver)) {
        const ClusterDbaSpec clusterSpec = resolveClusterDbaSpec(driver, profile);
        if (clusterMonitorFamilyFor(driver)) {
            if (auto *act = addIconAction(*menu, Icon::Dashboard,
                                          quesail::trText(QStringLiteral("集群监控与资源")),
                                          parent, [driver, profile, parent, clusterSpec] {
                                              if (driver == DatabaseKind::Kingbase) {
                                                  openCnPgToolsTarget(profile, parent, 4);
                                                  return;
                                              }
                                              if (clusterSpec.toolKey.isEmpty() || !clusterSpec.factory)
                                                  return;
                                              openDbaToolTarget(profile, parent, clusterSpec.toolKey,
                                                                clusterSpec.factory,
                                                                QStringLiteral("clusterMonitorPage"));
                                          }))
                act->setObjectName(QStringLiteral("clusterMonitorAction"));
        }
        if (auto *act = addIconAction(*menu, Icon::Run,
                                      quesail::trText(QStringLiteral("集群 SQL 广播")),
                                      parent, [driver, profile, parent, clusterSpec] {
                                          if (driver == DatabaseKind::Kingbase) {
                                              openCnPgToolsTarget(profile, parent, 5);
                                              return;
                                          }
                                          if (clusterSpec.toolKey.isEmpty() || !clusterSpec.factory)
                                              return;
                                          openDbaToolTarget(profile, parent, clusterSpec.toolKey,
                                                            clusterSpec.factory,
                                                            QStringLiteral("clusterSqlBroadcastPage"));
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
    const ClusterDbaSpec clusterSpec = resolveClusterDbaSpec(driver, profile);
    if (clusterSpec.toolKey.isEmpty() || !clusterSpec.factory)
        return;
    openDbaToolTarget(profile, parent, clusterSpec.toolKey,
                      clusterSpec.factory,
                      QStringLiteral("clusterMonitorPage"));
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
                             openDbaToolTarget(profile, parent, QStringLiteral("cassandra"),
                                               [profile, schemaName](QWidget *p) { return new CassandraToolsDialog(profile, p, 3, schemaName); });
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
                         openDbaToolTarget(profile, parent, QStringLiteral("milvus"),
                                           [profile, objectName](QWidget *p) { return new MilvusToolsDialog(profile, 1, objectName, p); });
                     });
        return;
    }
    if (d == DatabaseKind::DynamoDb &&
        nodeKind == QLatin1String("dynamoTable") && !objectName.trimmed().isEmpty()) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("DynamoDB 表与容量运维")),
                     QStringLiteral("contextDynamoTableTools"), parent,
                     [profile, parent, objectName] {
                         openDbaToolTarget(profile, parent, QStringLiteral("dynamoDb"),
                                           [profile, objectName](QWidget *p) { return new DynamoDbToolsDialog(profile, p, 0, objectName); });
                     });
        return;
    }
    if (d == DatabaseKind::HBase &&
        nodeKind == QLatin1String("hbaseTable") && !objectName.trimmed().isEmpty()) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("HBase 扫描与列族运维")),
                     QStringLiteral("contextHBaseTableTools"), parent,
                     [profile, parent, objectName] {
                         openDbaToolTarget(profile, parent, QStringLiteral("hbase"),
                                           [profile, objectName](QWidget *p) { return new HBaseToolsDialog(profile, p, 1, objectName); });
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
                         openDbaToolTarget(profile, parent, QStringLiteral("risingWave"),
                                           [profile, objectName](QWidget *p) { return new RisingWaveToolsDialog(profile, p, 0, objectName); });
                     });
        return;
    }
    if ((d == DatabaseKind::Neo4j || d == DatabaseKind::NebulaGraph) &&
        (nodeKind == QLatin1String("label") || nodeKind == QLatin1String("database"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("图 Schema 与运维诊断")),
                     QStringLiteral("contextNeo4jSchemaTools"), parent,
                     [profile, parent, objectName] {
                         openDbaToolTarget(profile, parent, QStringLiteral("neo4j"),
                                           [profile, objectName](QWidget *p) { return new Neo4jToolsDialog(profile, p, 0, objectName); });
                     });
        return;
    }
    if (isEtcd(d) && (nodeKind == QLatin1String("etcdKey") || nodeKind == QLatin1String("etcdPrefix"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("Etcd 快照 Diff 与集群运维")),
                     QStringLiteral("contextEtcdTools"), parent,
                     [profile, parent, objectName] {
                         openDbaToolTarget(profile, parent, QStringLiteral("etcd"),
                                           [profile, objectName](QWidget *p) { return new EtcdToolsDialog(profile, p, 0, objectName); });
                     });
        return;
    }
    if (d == DatabaseKind::Nacos &&
        (nodeKind == QLatin1String("nacosNamespace") || nodeKind == QLatin1String("nacosConfig"))) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("Nacos 跨环境 Diff 与运维")),
                     QStringLiteral("contextNacosTools"), parent,
                     [profile, parent, schemaName, objectName] {
                         openDbaToolTarget(profile, parent, QStringLiteral("nacos"),
                                           [profile, schemaName, objectName](QWidget *p) { return new NacosToolsDialog(profile, p, 0, schemaName, objectName); });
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
                         openDbaToolTarget(profile, parent, QStringLiteral("consul"),
                                           [profile, objectName](QWidget *p) { return new ConsulToolsDialog(profile, p, 0, objectName); });
                     });
        return;
    }
    if (d == DatabaseKind::ZooKeeper && nodeKind == QLatin1String("zooNode")) {
        menu->addSeparator();
        addDbaAction(menu, quesail::trText(QStringLiteral("ZooKeeper 锁排查与 ACL 运维")),
                     QStringLiteral("contextZooKeeperTools"), parent,
                     [profile, parent, objectName] {
                         openDbaToolTarget(profile, parent, QStringLiteral("zooKeeper"),
                                           [profile, objectName](QWidget *p) { return new ZooKeeperToolsDialog(profile, p, 0, objectName); });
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
                         openDbaToolTarget(profile, parent, QStringLiteral("apollo"),
                                           [profile, schemaName, objectName](QWidget *p) { return new ApolloToolsDialog(profile, p, 0, schemaName, objectName); });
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

} // namespace quesail::ui

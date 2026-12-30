// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/object_dependencies.hpp"
#include "quesail/database_types.hpp"
#include "quesail/intersystems.hpp"
#include <QSet>
#include <QStringList>

namespace quesail {
namespace {
using K = DatabaseKind;

QString quoteSqlList(const QStringList &items) {
    QStringList quoted;
    quoted.reserve(items.size());
    for (const auto &item : items) {
        QString escaped = item;
        escaped.replace(QLatin1Char('\''), QLatin1String("''"));
        quoted << (QLatin1Char('\'') + escaped + QLatin1Char('\''));
    }
    return quoted.join(QLatin1Char(','));
}

QStringList postgresSystemSchemas(K driver) {
    QStringList names;
    names << QStringLiteral("information_schema") << QStringLiteral("pg_catalog")
          << QStringLiteral("pg_toast");
    if (usesGaussCatalog(driver)) {
        names << QStringLiteral("db4ai") << QStringLiteral("snapshot")
              << QStringLiteral("sys") << QStringLiteral("sqladvisor")
              << QStringLiteral("blockchain") << QStringLiteral("cstore")
              << QStringLiteral("pkg_service");
    }
    if (driver == K::Kingbase) {
        names << QStringLiteral("sys") << QStringLiteral("sys_catalog")
              << QStringLiteral("plsql_debug") << QStringLiteral("sysaudit")
              << QStringLiteral("sysmac") << QStringLiteral("xlog_record_read")
              << QStringLiteral("src_restrict");
    }
    if (driver == K::UxDb) {
        names << QStringLiteral("sys") << QStringLiteral("ux_catalog")
              << QStringLiteral("uxaudit");
    }
    if (driver == K::HighGo) {
        names << QStringLiteral("sys") << QStringLiteral("hg_catalog")
              << QStringLiteral("hg_security") << QStringLiteral("hg_audit")
              << QStringLiteral("oracle_catalog") << QStringLiteral("wmsys")
              << QStringLiteral("dbms_alert") << QStringLiteral("dbms_assert")
              << QStringLiteral("dbms_output") << QStringLiteral("dbms_pipe")
              << QStringLiteral("dbms_random") << QStringLiteral("dbms_utility")
              << QStringLiteral("plunit") << QStringLiteral("plvchr")
              << QStringLiteral("plvdate") << QStringLiteral("plvlex")
              << QStringLiteral("plvstr") << QStringLiteral("plvsubst")
              << QStringLiteral("utl_file");
    }
    if (driver == K::PolarDbPostgres) {
        names << QStringLiteral("sys") << QStringLiteral("polar_catalog")
              << QStringLiteral("polar_ivm") << QStringLiteral("polar_matview")
              << QStringLiteral("polar_matview_monitor")
              << QStringLiteral("polar_autonest_dimv")
              << QStringLiteral("polar_feature_utils") << QStringLiteral("wmsys");
    }
    if (driver == K::CockroachDb) {
        names << QStringLiteral("crdb_internal") << QStringLiteral("pg_extension");
    }
    if (driver == K::Cloudberry) {
        names << QStringLiteral("gp_toolkit") << QStringLiteral("gp_internal");
    }
    if (driver == K::TimescaleDb) {
        names << QStringLiteral("timescaledb_information")
              << QStringLiteral("timescaledb_experimental");
    }
    if (driver == K::Hologres) {
        names << QStringLiteral("hologres") << QStringLiteral("hologres_statistic")
              << QStringLiteral("hologres_streaming_mv") << QStringLiteral("hg_recyclebin");
    }
    if (driver == K::IvorySql) names << QStringLiteral("sys");
    if (driver == K::Doltgres) names << QStringLiteral("dolt");
    if (driver == K::KwDb) names << QStringLiteral("kwdb_internal");
    if (driver == K::RisingWave) names << QStringLiteral("rw_catalog");
    names.removeDuplicates();
    return names;
}

const QSet<QString> &oracleSystemOwners() {
    static const QSet<QString> kOwners{
        QStringLiteral("sys"), QStringLiteral("system"), QStringLiteral("sysaux"),
        QStringLiteral("outln"), QStringLiteral("xdb"), QStringLiteral("mdsys"),
        QStringLiteral("ctxsys"), QStringLiteral("ordsys"), QStringLiteral("wmsys"),
        QStringLiteral("dbsnmp"), QStringLiteral("audsys"),
        QStringLiteral("gsmadmin_internal"), QStringLiteral("ojvmsys"),
        QStringLiteral("lbacsys"), QStringLiteral("appqossys"),
        QStringLiteral("dvsys"), QStringLiteral("dvf"), QStringLiteral("ggsys"),
        QStringLiteral("orddata"), QStringLiteral("ordplugins"),
        QStringLiteral("olapsys"), QStringLiteral("anonymous"),
        QStringLiteral("sysbackup"), QStringLiteral("sysdg"),
        QStringLiteral("syskm"), QStringLiteral("sysrac"),
        QStringLiteral("sys$umf"), QStringLiteral("dip"), QStringLiteral("xs$null"),
        QStringLiteral("gsmcatuser"), QStringLiteral("gsmuser"),
        QStringLiteral("gsmrootuser"), QStringLiteral("remote_scheduler_agent"),
        QStringLiteral("dbsfwuser"), QStringLiteral("si_informtn_schema"),
        QStringLiteral("spatial_csw_admin_usr"), QStringLiteral("spatial_wfs_admin_usr"),
        QStringLiteral("mddata"), QStringLiteral("exfsys"), QStringLiteral("sysman"),
        QStringLiteral("mgmt_view"), QStringLiteral("tsmsys"),
        QStringLiteral("owbsys"), QStringLiteral("owbsys_audit"),
        QStringLiteral("apex_public_user"), QStringLiteral("flows_files"),
        QStringLiteral("vecsys"), QStringLiteral("ggsharedcap"),
        QStringLiteral("dgpdb_int")};
    return kOwners;
}

QStringList oracleFamilyOwnersUpper(K driver) {
    QStringList out;
    if (driver == K::Dameng) {
        out = QStringList{QStringLiteral("SYS"), QStringLiteral("SYSDBA"),
                          QStringLiteral("SYSAUDITOR"), QStringLiteral("SYSSSO"),
                          QStringLiteral("SYSDBO"), QStringLiteral("CTISYS"),
                          QStringLiteral("SYSGEO"), QStringLiteral("SYSGEO2"),
                          QStringLiteral("SYSJOB"), QStringLiteral("SYSBM"),
                          QStringLiteral("SYSMAIL"), QStringLiteral("SYSRESOURCE")};
        return out;
    }
    if (driver == K::YashanDb) {
        out = QStringList{QStringLiteral("SYS"), QStringLiteral("SYSAUDITOR"),
                          QStringLiteral("SYSSSO"), QStringLiteral("SYSBACKUP")};
        return out;
    }
    if (driver == K::XuguDb) {
        out = QStringList{QStringLiteral("SYS"), QStringLiteral("SYSTEM"),
                          QStringLiteral("SYSSSO"), QStringLiteral("SYSAUDITOR")};
        return out;
    }
    if (driver == K::Oscar) {
        out = QStringList{QStringLiteral("INFO_SCHEM"), QStringLiteral("INFORMATION_SCHEMA"),
                          QStringLiteral("SYS"), QStringLiteral("SYS_CATALOG"),
                          QStringLiteral("SYS_TOAST"), QStringLiteral("PG_CATALOG"),
                          QStringLiteral("PG_TOAST")};
        return out;
    }
    if (driver == K::SunDb) {
        out = QStringList{QStringLiteral("DEFINITION_SCHEMA"),
                          QStringLiteral("DICTIONARY_SCHEMA"),
                          QStringLiteral("FIXED_TABLE_SCHEMA"),
                          QStringLiteral("INFORMATION_SCHEMA"),
                          QStringLiteral("PERFORMANCE_VIEW_SCHEMA"),
                          QStringLiteral("SYS"), QStringLiteral("SYSTEM")};
        return out;
    }
    if (driver == K::OceanBaseOracle) {
        out = QStringList{QStringLiteral("SYS"), QStringLiteral("OCEANBASE"),
                          QStringLiteral("LBACSYS"), QStringLiteral("ORDSYS"),
                          QStringLiteral("PUBLIC")};
        return out;
    }
    const auto &owners = oracleSystemOwners();
    out.reserve(owners.size());
    for (const auto &owner : owners) out << owner.toUpper();
    out.sort();
    return out;
}

bool isPostgresFamily(K driver) {
    return usesPostgresCatalogDdl(driver) || usesGaussCatalog(driver) ||
           isDistributedPostgres(driver) || driver == K::Doltgres ||
           driver == K::Kingbase || driver == K::UxDb || driver == K::KwDb ||
           driver == K::Redshift || driver == K::Hologres || isStreamingSql(driver);
}

bool isMysqlFamily(K driver) {
    return isMySqlFamily(driver) || isAnalyticalMySql(driver) || driver == K::Dolt ||
           driver == K::SelectDb || driver == K::SingleStore ||
           driver == K::CustomMySql || driver == K::GBase8a;
}

bool isOracleFamily(K driver) {
    return usesOracleSql(driver) || driver == K::Dameng || driver == K::YashanDb ||
           driver == K::Oscar || driver == K::XuguDb || driver == K::SunDb;
}
} // namespace

bool isDependencySystemSchema(DatabaseKind driver, const QString &schema) {
    const QString name = schema.trimmed().toCaseFolded();
    if (name.isEmpty()) return false;
    if (isInterSystems(driver)) return interSystemsSystemSchema(schema.trimmed());
    if (isGenericJdbc(driver)) {
        static const QSet<QString> kJdbc{
            QStringLiteral("information_schema"), QStringLiteral("sys"),
            QStringLiteral("syscat"), QStringLiteral("sysfun"),
            QStringLiteral("sysibm"), QStringLiteral("sysibmadm"),
            QStringLiteral("sysproc"), QStringLiteral("sysstat"),
            QStringLiteral("syscs_diag"), QStringLiteral("syscs_util"),
            QStringLiteral("sysibmadmin")};
        return name.startsWith(QLatin1String("pg_")) || kJdbc.contains(name);
    }
    if (isPostgresFamily(driver)) {
        if (name.startsWith(QLatin1String("pg_temp")) ||
            name.startsWith(QLatin1String("pg_toast")))
            return true;
        if (usesGaussCatalog(driver) &&
            (name.startsWith(QLatin1String("dbe_")) ||
             name.startsWith(QLatin1String("pg_")) ||
             name.startsWith(QLatin1String("gs_"))))
            return true;
        if (driver == K::Kingbase &&
            (name.startsWith(QLatin1String("sys_temp_")) ||
             name.startsWith(QLatin1String("sys_toast"))))
            return true;
        if (driver == K::UxDb &&
            (name.startsWith(QLatin1String("ux_toast")) ||
             name.startsWith(QLatin1String("ux_temp_")) ||
             name.startsWith(QLatin1String("plsql_debug"))))
            return true;
        if (driver == K::Cloudberry && name.startsWith(QLatin1String("pg_aoseg")))
            return true;
        if (driver == K::TimescaleDb && name.startsWith(QLatin1String("_timescaledb_")))
            return true;
        if (driver == K::Materialize && name.startsWith(QLatin1String("mz_")))
            return true;
        const auto schemas = postgresSystemSchemas(driver);
        return schemas.contains(name);
    }
    if (isOracleFamily(driver)) {
        if (driver == K::Oscar &&
            (name.startsWith(QLatin1String("sys_temp_")) ||
             name.startsWith(QLatin1String("pg_temp_"))))
            return true;
        if (usesOracleSql(driver) &&
            (name.startsWith(QLatin1String("apex_")) ||
             name.startsWith(QLatin1String("ords_"))))
            return true;
        const auto owners = oracleFamilyOwnersUpper(driver);
        return owners.contains(name.toUpper());
    }
    if (isMysqlFamily(driver)) {
        static const QSet<QString> kMysql{
            QStringLiteral("mysql"), QStringLiteral("information_schema"),
            QStringLiteral("performance_schema"), QStringLiteral("sys")};
        return kMysql.contains(name);
    }
    if (driver == K::SQLServer) {
        static const QSet<QString> kMssql{
            QStringLiteral("sys"), QStringLiteral("information_schema"),
            QStringLiteral("guest"), QStringLiteral("db_owner"),
            QStringLiteral("db_accessadmin"), QStringLiteral("db_securityadmin"),
            QStringLiteral("db_ddladmin"), QStringLiteral("db_backupoperator"),
            QStringLiteral("db_datareader"), QStringLiteral("db_datawriter"),
            QStringLiteral("db_denydatareader"), QStringLiteral("db_denydatawriter")};
        return kMssql.contains(name);
    }
    if (driver == K::Db2) {
        return name.startsWith(QLatin1String("sys")) || name == QLatin1String("nullid") ||
               name == QLatin1String("sqlj") || name == QLatin1String("db2qp");
    }
    if (driver == K::SapHana) {
        return name == QLatin1String("sys") || name == QLatin1String("system") ||
               name == QLatin1String("information_schema") ||
               name.startsWith(QLatin1String("_sys_"));
    }
    if (driver == K::Derby) {
        return name.startsWith(QLatin1String("sys")) || name == QLatin1String("sqlj") ||
               name == QLatin1String("nullid") || name == QLatin1String("session");
    }
    if (isH2Family(driver) || driver == K::HsqlDb) {
        static const QSet<QString> kH2{
            QStringLiteral("information_schema"), QStringLiteral("system_schema"),
            QStringLiteral("system_lobs"), QStringLiteral("definition_schema"),
            QStringLiteral("session"), QStringLiteral("sqlj")};
        return kH2.contains(name);
    }
    if (driver == K::ClickHouse || driver == K::Databend) {
        return name == QLatin1String("system") || name == QLatin1String("information_schema");
    }
    if (driver == K::Vertica) {
        static const QSet<QString> kVertica{
            QStringLiteral("v_catalog"), QStringLiteral("v_monitor"),
            QStringLiteral("v_internal"), QStringLiteral("information_schema")};
        return kVertica.contains(name);
    }
    if (driver == K::Exasol) {
        return name == QLatin1String("sys") || name == QLatin1String("exa_statistics") ||
               name == QLatin1String("information_schema");
    }
    if (driver == K::Teradata) {
        static const QSet<QString> kTeradata{
            QStringLiteral("dbc"), QStringLiteral("sys_calendar"),
            QStringLiteral("syslib"), QStringLiteral("sysadmin"),
            QStringLiteral("sysudtlib"), QStringLiteral("sysuif"),
            QStringLiteral("sysbar"), QStringLiteral("td_sysfnlib"),
            QStringLiteral("td_sysxml"), QStringLiteral("td_sysgpl"),
            QStringLiteral("tdstats"), QStringLiteral("tdwm"),
            QStringLiteral("console"), QStringLiteral("crashdumps"),
            QStringLiteral("locklogshredder"), QStringLiteral("sqlj"),
            QStringLiteral("systemfe"), QStringLiteral("dbcmngr"),
            QStringLiteral("pdcrinfo"), QStringLiteral("pdcrmngr"),
            QStringLiteral("pdcrtbl")};
        return kTeradata.contains(name);
    }
    if (driver == K::DuckDb) {
        return name == QLatin1String("information_schema") ||
               name == QLatin1String("pg_catalog");
    }
    if (driver == K::Dremio) {
        const auto root = name.startsWith(QLatin1Char('"')) ? name.section(QLatin1Char('"'), 1, 1)
                                                            : name.section(QLatin1Char('.'), 0, 0);
        return root == QLatin1String("sys") || root == QLatin1String("information_schema");
    }
    if (isTrinoFamily(driver) || driver == K::Kylin || driver == K::Hive ||
        usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver) ||
        driver == K::DatabricksSql || driver == K::Impala || driver == K::Snowflake) {
        return name == QLatin1String("information_schema") ||
               name == QLatin1String("system");
    }
    if (driver == K::BigQuery) {
        return name == QLatin1String("information_schema") ||
               name.startsWith(QLatin1String("_script")) ||
               name.startsWith(QLatin1String("_session"));
    }
    if (isCqlFamily(driver)) {
        return name == QLatin1String("system") || name.startsWith(QLatin1String("system_"));
    }
    return false;
}

bool isDependencySystemObject(DatabaseKind driver, const CatalogDependencyObject &object) {
    if (isDependencySystemSchema(driver, object.schema)) return true;
    if (object.schema.isEmpty() && !object.database.isEmpty() &&
        isDependencySystemSchema(driver, object.database))
        return true;
    const QString objLower = object.object.trimmed().toCaseFolded();
    if (objLower.isEmpty()) return false;
    if (driver == K::Firebird) {
        return objLower.startsWith(QLatin1String("rdb$")) ||
               objLower.startsWith(QLatin1String("mon$")) ||
               objLower.startsWith(QLatin1String("sec$"));
    }
    if (driver == K::SQLite || usesRemoteSqliteDialect(driver)) {
        return objLower.startsWith(QLatin1String("sqlite_"));
    }
    if (driver == K::Dameng) {
        return objLower.startsWith(QLatin1String("mtab$_")) ||
               objLower.startsWith(QLatin1String("mlog$_"));
    }
    if (driver == K::Dolt || driver == K::Doltgres) {
        return objLower.startsWith(QLatin1String("dolt_"));
    }
    if (driver == K::Informix || driver == K::GBase8s) {
        return object.schema.trimmed().compare(QLatin1String("informix"), Qt::CaseInsensitive) == 0 &&
               objLower.startsWith(QLatin1String("sys"));
    }
    return false;
}

QString dependencyPostgresSystemSchemaSql(DatabaseKind driver, const QString &column) {
    QStringList parts;
    parts << (column + QStringLiteral(" NOT IN (") + quoteSqlList(postgresSystemSchemas(driver)) +
              QLatin1Char(')'));
    parts << (column + QStringLiteral(" NOT LIKE 'pg_temp%'"));
    parts << (column + QStringLiteral(" NOT LIKE 'pg_toast%'"));
    if (usesGaussCatalog(driver)) {
        parts << (column + QStringLiteral(" NOT LIKE 'dbe_%'"));
        parts << (column + QStringLiteral(" NOT LIKE 'pg_%'"));
        parts << (column + QStringLiteral(" NOT LIKE 'gs_%'"));
    }
    if (driver == K::Kingbase) {
        parts << (column + QStringLiteral(" NOT LIKE 'sys_temp_%'"));
        parts << (column + QStringLiteral(" NOT LIKE 'sys_toast%'"));
    }
    if (driver == K::UxDb) {
        parts << (column + QStringLiteral(" NOT LIKE 'ux_toast%'"));
        parts << (column + QStringLiteral(" NOT LIKE 'ux_temp_%'"));
        parts << (column + QStringLiteral(" NOT LIKE 'plsql_debug%'"));
    }
    if (driver == K::Cloudberry) {
        parts << (column + QStringLiteral(" NOT LIKE 'pg_aoseg%'"));
    }
    if (driver == K::TimescaleDb) {
        parts << (column + QStringLiteral(" NOT LIKE '_timescaledb_%'"));
    }
    if (driver == K::Materialize) {
        parts << (column + QStringLiteral(" NOT LIKE 'mz_%'"));
    }
    return parts.join(QStringLiteral(" AND "));
}

QString dependencyOracleSystemOwnerSql(DatabaseKind driver, const QString &column) {
    QStringList parts;
    parts << (column + QStringLiteral(" NOT IN (") +
              quoteSqlList(oracleFamilyOwnersUpper(driver)) + QLatin1Char(')'));
    if (driver == K::Oscar) {
        parts << (column + QStringLiteral(" NOT LIKE 'SYS_TEMP_%'"));
        parts << (column + QStringLiteral(" NOT LIKE 'PG_TEMP_%'"));
    } else if (usesOracleSql(driver)) {
        parts << (column + QStringLiteral(" NOT LIKE 'APEX_%'"));
        parts << (column + QStringLiteral(" NOT LIKE 'ORDS_%'"));
    }
    return parts.join(QStringLiteral(" AND "));
}

} // namespace quesail

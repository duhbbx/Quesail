// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sequence_design.hpp"

#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

[[noreturn]] void failSequenceValue(const char *msg) {
    throw std::runtime_error(msg);
}

QString escapeSingleQuoted(QString value) {
    return value.replace(QLatin1Char('\''), QStringLiteral("''"));
}

QString quoteIdentifier(const QString &value, char q) {
    QString out = value;
    const QString ch = QString(QLatin1Char(q));
    return ch + out.replace(ch, ch + ch) + ch;
}

void validateSequenceValueTarget(const ConnectionProfile &profile,
                                 const CatalogNode &node) {
    if (!supportsSequences(profile))
        failSequenceValue("此连接不支持独立序列对象");
    if (node.kind != QLatin1String("sequence") || node.object.isEmpty())
        failSequenceValue("请选择有效的序列对象");
}

QString buildSequenceValueSql(const ConnectionProfile &profile,
                              const CatalogNode &node,
                              bool next) {
    validateSequenceValueTarget(profile, node);
    const QString qname = sequenceQualifiedName(profile, node);
    const QString escapedQName = escapeSingleQuoted(qname);
    const QString escapedObj = escapeSingleQuoted(node.object);

    switch (profile.driver) {
    // PostgreSQL family (fresh-session safe via direct sequence row read)
    case K::PostgreSQL:
    case K::CustomPostgres:
    case K::PolarDbPostgres:
    case K::IvorySql:
    case K::TimescaleDb:
    case K::YugabyteDb:
    case K::Cloudberry:
    case K::OpenTenBase:
    case K::Kingbase:
    case K::UxDb:
    case K::GaussDb:
    case K::OpenGauss:
    case K::MogDb:
    case K::GBase8c:
    case K::HighGo:
    case K::Vastbase:
    case K::Doltgres:
        return next ? QStringLiteral("SELECT nextval('") + escapedQName + QStringLiteral("');")
                    : QStringLiteral("SELECT last_value, is_called FROM ") + qname + QLatin1Char(';');

    // CockroachDB & KWDB (currval only; direct SELECT from sequence is disallowed)
    case K::CockroachDb:
    case K::KwDb:
        return (next ? QStringLiteral("SELECT nextval('")
                     : QStringLiteral("SELECT currval('")) +
               escapedQName + QStringLiteral("');");

    // DuckDB (fresh-session safe via duckdb_sequences())
    case K::DuckDb:
        if (next)
            return QStringLiteral("SELECT nextval('") + escapedQName + QStringLiteral("');");
        return QStringLiteral("SELECT last_value FROM duckdb_sequences() WHERE sequence_name = '") +
               escapedObj + QLatin1Char('\'') +
               (node.schema.isEmpty()
                    ? QString{}
                    : QStringLiteral(" AND schema_name = '") +
                          escapeSingleQuoted(node.schema) + QLatin1Char('\'')) +
               QLatin1Char(';');

    // Oracle family (fresh-session safe via ALL_SEQUENCES.LAST_NUMBER)
    case K::Oracle:
    case K::OceanBaseOracle:
    case K::Dameng:
    case K::YashanDb:
    case K::SunDb:
        if (next)
            return QStringLiteral("SELECT ") + qname + QStringLiteral(".NEXTVAL FROM DUAL;");
        return QStringLiteral("SELECT LAST_NUMBER FROM ALL_SEQUENCES WHERE SEQUENCE_NAME = '") +
               escapedObj + QLatin1Char('\'') +
               (node.schema.isEmpty()
                    ? QString{}
                    : QStringLiteral(" AND SEQUENCE_OWNER = '") +
                          escapeSingleQuoted(node.schema) + QLatin1Char('\'')) +
               QLatin1Char(';');

    // OceanBase MySQL & XuguDB
    case K::OceanBase:
    case K::XuguDb:
        return QStringLiteral("SELECT ") + qname +
               (next ? QStringLiteral(".NEXTVAL FROM DUAL;")
                     : QStringLiteral(".CURRVAL FROM DUAL;"));

    // SQL Server
    case K::SQLServer:
        if (next)
            return QStringLiteral("SELECT NEXT VALUE FOR ") + qname + QLatin1Char(';');
        return QStringLiteral("SELECT current_value FROM sys.sequences WHERE name = N'") +
               escapedObj + QLatin1Char('\'') +
               (node.schema.isEmpty()
                    ? QString{}
                    : QStringLiteral(" AND SCHEMA_NAME(schema_id) = N'") +
                          escapeSingleQuoted(node.schema) + QLatin1Char('\'')) +
               QLatin1Char(';');

    // MariaDB
    case K::MariaDB:
        return next ? QStringLiteral("SELECT NEXT VALUE FOR ") + qname + QLatin1Char(';')
                    : QStringLiteral("SELECT LASTVAL(") + qname + QStringLiteral(");");

    // TiDB
    case K::TiDB:
        return (next ? QStringLiteral("SELECT NEXTVAL(")
                     : QStringLiteral("SELECT LASTVAL(")) +
               qname + QStringLiteral(");");

    // H2, HSQLDB, Oscar
    case K::H2:
    case K::H2Legacy:
    case K::HsqlDb:
    case K::Oscar:
        return (next ? QStringLiteral("SELECT NEXT VALUE FOR ")
                     : QStringLiteral("SELECT CURRENT VALUE FOR ")) +
               qname + QLatin1Char(';');

    // IBM Db2
    case K::Db2:
        return (next ? QStringLiteral("VALUES NEXT VALUE FOR ")
                     : QStringLiteral("VALUES PREVIOUS VALUE FOR ")) +
               qname + QLatin1Char(';');

    // Apache Derby
    case K::Derby:
        if (next)
            return QStringLiteral("VALUES (NEXT VALUE FOR ") + qname + QStringLiteral(");");
        return QStringLiteral("SELECT CURRENTVALUE FROM SYS.SYSSEQUENCES s "
                              "JOIN SYS.SYSSCHEMAS sc ON sc.SCHEMAID = s.SCHEMAID "
                              "WHERE s.SEQUENCENAME = '") +
               escapedObj + QLatin1Char('\'') +
               (node.schema.isEmpty()
                    ? QString{}
                    : QStringLiteral(" AND sc.SCHEMANAME = '") +
                          escapeSingleQuoted(node.schema) + QLatin1Char('\'')) +
               QLatin1Char(';');

    // Firebird
    case K::Firebird:
        return next ? QStringLiteral("SELECT NEXT VALUE FOR ") + qname +
                          QStringLiteral(" FROM RDB$DATABASE;")
                    : QStringLiteral("SELECT GEN_ID(") + qname +
                          QStringLiteral(", 0) FROM RDB$DATABASE;");

    // Informix & GBase 8s
    case K::Informix:
    case K::GBase8s:
        return QStringLiteral("SELECT ") + qname +
               (next ? QStringLiteral(".NEXTVAL FROM systables WHERE tabid = 1;")
                     : QStringLiteral(".CURRVAL FROM systables WHERE tabid = 1;"));

    // SAP HANA
    case K::SapHana:
        return QStringLiteral("SELECT ") + qname +
               (next ? QStringLiteral(".NEXTVAL FROM DUMMY;")
                     : QStringLiteral(".CURRVAL FROM DUMMY;"));

    // Vertica
    case K::Vertica:
        return (next ? QStringLiteral("SELECT NEXTVAL('")
                     : QStringLiteral("SELECT CURRVAL('")) +
               escapedQName + QStringLiteral("');");

    // Snowflake
    case K::Snowflake:
        if (next)
            return QStringLiteral("SELECT ") + qname + QStringLiteral(".NEXTVAL;");
        return QStringLiteral("SELECT * FROM ") +
               (node.database.isEmpty()
                    ? QString{}
                    : quoteIdentifier(node.database, '"') + QLatin1Char('.')) +
               QStringLiteral("INFORMATION_SCHEMA.SEQUENCES WHERE SEQUENCE_NAME = '") +
               escapedObj + QLatin1Char('\'') +
               (node.schema.isEmpty()
                    ? QString{}
                    : QStringLiteral(" AND SEQUENCE_SCHEMA = '") +
                          escapeSingleQuoted(node.schema) + QLatin1Char('\'')) +
               QLatin1Char(';');

    // Apache Phoenix
    case K::Phoenix:
        return (next ? QStringLiteral("SELECT NEXT VALUE FOR ")
                     : QStringLiteral("SELECT CURRENT VALUE FOR ")) +
               qname + QStringLiteral(" FROM SYSTEM.CATALOG LIMIT 1;");

    // Google Cloud Spanner
    case K::Spanner:
        if (next)
            return QStringLiteral("SELECT GET_NEXT_SEQUENCE_VALUE(SEQUENCE ") +
                   qname + QStringLiteral(");");
        return QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.SEQUENCES WHERE NAME = '") +
               escapedObj + QStringLiteral("';");

    case K::SpannerPostgres:
        if (next)
            return QStringLiteral("SELECT nextval('") + escapedQName + QStringLiteral("');");
        return QStringLiteral("SELECT * FROM information_schema.sequences WHERE sequence_name = '") +
               escapedObj + QStringLiteral("';");

    // Databend
    case K::Databend:
        return next ? QStringLiteral("SELECT NEXTVAL(") + qname + QStringLiteral(");")
                    : QStringLiteral("SHOW SEQUENCES;");

    // Transwarp Inceptor / ArgoDB
    case K::Inceptor:
    case K::ArgoDb:
        return QStringLiteral("SELECT ") + qname +
               (next ? QStringLiteral(".NEXTVAL FROM system.dual;")
                     : QStringLiteral(".CURRVAL FROM system.dual;"));

    // PolarDB-X, PolarDB-X Standard, GreatSQL, GoldenDB, TDSQL
    case K::PolarDbX:
    case K::GoldenDb:
        return QStringLiteral("SELECT ") + qname +
               (next ? QStringLiteral(".NEXTVAL;")
                     : QStringLiteral(".CURRVAL;"));

    case K::PolarDbXStandard:
    case K::GreatSql:
        return (next ? QStringLiteral("SELECT NEXTVAL(")
                     : QStringLiteral("SELECT CURRVAL(")) +
               qname + QStringLiteral(");");

    case K::TdSql:
        return (next ? QStringLiteral("SELECT TDSQL_NEXTVAL(")
                     : QStringLiteral("SELECT TDSQL_LASTVAL(")) +
               qname + QStringLiteral(");");

    default:
        failSequenceValue("此连接不支持独立序列对象");
    }
}
} // namespace

QString sequenceNextValueSql(const ConnectionProfile &profile,
                             const CatalogNode &node) {
    return buildSequenceValueSql(profile, node, true);
}

QString sequenceCurrentValueSql(const ConnectionProfile &profile,
                                const CatalogNode &node) {
    return buildSequenceValueSql(profile, node, false);
}

} // namespace quesail

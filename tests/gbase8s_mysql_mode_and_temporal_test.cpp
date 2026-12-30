// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../src/core/data_edit_policy.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/informix.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QString>
#include <QTime>
#include <QVariant>
#include <cstdio>
#include <cstdlib>

using namespace quesail;

#define GB_REQUIRE(cond)                                                                            \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            std::abort();                                                                           \
        }                                                                                           \
    } while (false)

static TableColumn makeCol(const QString &name, const QString &type) {
    TableColumn c;
    c.name = name;
    c.type = type;
    return c;
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);

    // 1. P0: informixScalarColumn accepts TINYINT, DATETIME, TIMESTAMP, UNSIGNED variants
    {
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c1"), QStringLiteral("TINYINT"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c2"), QStringLiteral("tinyint(1) unsigned"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c3"), QStringLiteral("bigint(20) unsigned"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c4"), QStringLiteral("INT(10) UNSIGNED"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c5"), QStringLiteral("DATETIME"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c6"), QStringLiteral("DATETIME YEAR TO SECOND"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c7"), QStringLiteral("DATETIME YEAR TO FRACTION(3)"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c8"), QStringLiteral("TIMESTAMP"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c9"), QStringLiteral("TIMESTAMP(6)"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c10"), QStringLiteral("DATE"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c11"), QStringLiteral("TIME"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c12"), QStringLiteral("MEDIUMINT UNSIGNED"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c13"), QStringLiteral("DOUBLE"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c14"), QStringLiteral("BIT(1)"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c15"), QStringLiteral("YEAR"))));
        GB_REQUIRE(informixScalarColumn(makeCol(QStringLiteral("c16"), QStringLiteral("BOOL"))));

        // Non-scalar types remain rejected
        GB_REQUIRE(!informixScalarColumn(makeCol(QStringLiteral("b1"), QStringLiteral("BLOB"))));
        GB_REQUIRE(!informixScalarColumn(makeCol(QStringLiteral("b2"), QStringLiteral("CLOB"))));
        GB_REQUIRE(!informixScalarColumn(makeCol(QStringLiteral("b3"), QStringLiteral("BYTE"))));
        GB_REQUIRE(!informixScalarColumn(makeCol(QStringLiteral("b4"), QStringLiteral("TEXT"))));
        GB_REQUIRE(!informixScalarColumn(makeCol(QStringLiteral("b5"), QStringLiteral("JSON"))));
    }

    // 2. P0: gbase8sMySqlMode detection
    {
        ConnectionProfile p;
        p.driver = DatabaseKind::GBase8s;
        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:gbasedbt-sqli://127.0.0.1:9088/app:GBASEDBTSERVER=gbase01;SQLMODE=MYSQL");
        GB_REQUIRE(gbase8sMySqlMode(p));

        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:gbasedbt-sqli://127.0.0.1:9088/app:SQLMODE=mysql;DELIMIDENT=y;");
        GB_REQUIRE(gbase8sMySqlMode(p));

        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:gbasedbt-sqli://127.0.0.1:9088/app:SQLMODE=GBASE;DELIMIDENT=y");
        GB_REQUIRE(!gbase8sMySqlMode(p));

        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:gbasedbt-sqli://127.0.0.1:9088/app:SQLMODE=ORACLE");
        GB_REQUIRE(!gbase8sMySqlMode(p));

        p.jdbcConnectionUrl.clear();
        GB_REQUIRE(!gbase8sMySqlMode(p));

        p.driver = DatabaseKind::Informix;
        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:informix-sqli://127.0.0.1:9088/app:SQLMODE=MYSQL");
        GB_REQUIRE(!gbase8sMySqlMode(p));
    }

    // 3. P0: bindDataColumn emits JdbcTypedParameter for GBase8s / Informix temporal columns
    {
        for (DatabaseKind k : {DatabaseKind::GBase8s, DatabaseKind::Informix}) {
            const TableColumn dateCol = makeCol(QStringLiteral("created_date"), QStringLiteral("DATE"));
            const TableColumn dtCol = makeCol(QStringLiteral("created_at"), QStringLiteral("DATETIME YEAR TO SECOND"));
            const TableColumn tsCol = makeCol(QStringLiteral("updated_at"), QStringLiteral("TIMESTAMP(3)"));
            const TableColumn intCol = makeCol(QStringLiteral("id"), QStringLiteral("bigint(20) unsigned"));
            const TableColumn strCol = makeCol(QStringLiteral("name"), QStringLiteral("VARCHAR(120)"));

            auto checkTyped = [](const QVariant &v, int expectedType, const QString &expectedText, bool expectNull = false) {
                GB_REQUIRE(v.userType() == qMetaTypeId<JdbcTypedParameter>());
                const auto typed = v.value<JdbcTypedParameter>();
                GB_REQUIRE(typed.type == expectedType);
                if (expectNull) {
                    GB_REQUIRE(typed.value.isNull());
                } else {
                    GB_REQUIRE(typed.value.toString() == expectedText);
                }
            };

            QVector<QVariant> args;
            GB_REQUIRE(bindDataColumn(args, QStringLiteral("2026-03-15"), k, dateCol) == QStringLiteral("?"));
            checkTyped(args.last(), 91, QStringLiteral("2026-03-15"));

            args.clear();
            bindDataColumn(args, QStringLiteral("2026/03/15"), k, dateCol);
            checkTyped(args.last(), 91, QStringLiteral("2026-03-15"));

            args.clear();
            bindDataColumn(args, QStringLiteral("2026-03-15 00:00:00"), k, dateCol);
            checkTyped(args.last(), 91, QStringLiteral("2026-03-15"));

            args.clear();
            bindDataColumn(args, QDate(2026, 3, 15), k, dateCol);
            checkTyped(args.last(), 91, QStringLiteral("2026-03-15"));

            args.clear();
            bindDataColumn(args, QVariant{}, k, dateCol);
            checkTyped(args.last(), 91, QString{}, true);

            args.clear();
            bindDataColumn(args, QStringLiteral("2026-03-15 12:30"), k, dtCol);
            checkTyped(args.last(), 93, QStringLiteral("2026-03-15 12:30:00"));

            args.clear();
            bindDataColumn(args, QStringLiteral("2026-03-15T12:30:00"), k, dtCol);
            checkTyped(args.last(), 93, QStringLiteral("2026-03-15 12:30:00"));

            args.clear();
            bindDataColumn(args, QStringLiteral("2026-03-15"), k, tsCol);
            checkTyped(args.last(), 93, QStringLiteral("2026-03-15 00:00:00"));

            args.clear();
            bindDataColumn(args, QDateTime(QDate(2026, 3, 15), QTime(12, 30, 45)), k, tsCol);
            checkTyped(args.last(), 93, QStringLiteral("2026-03-15 12:30:45"));

            args.clear();
            bindDataColumn(args, QVariant{}, k, dtCol);
            checkTyped(args.last(), 93, QString{}, true);

            // Non-temporal columns must stay plain QVariant
            args.clear();
            bindDataColumn(args, qint64(42), k, intCol);
            GB_REQUIRE(args.last().userType() != qMetaTypeId<JdbcTypedParameter>());

            args.clear();
            bindDataColumn(args, QStringLiteral("hello"), k, strCol);
            GB_REQUIRE(args.last().userType() != qMetaTypeId<JdbcTypedParameter>());
        }
    }

    // 4. P1: GBase8s SQLMODE=MYSQL automatically routes compiler & script dialect to MySQL
    {
        ConnectionProfile mysqlMode;
        mysqlMode.driver = DatabaseKind::GBase8s;
        mysqlMode.jdbcConnectionUrl = QStringLiteral(
            "jdbc:gbasedbt-sqli://127.0.0.1:9088/vote_db:GBASEDBTSERVER=gbase01;SQLMODE=MYSQL");

        const auto versions = compilerServerVersions(mysqlMode);
        const auto profile = compilerProfileFor(mysqlMode.driver, versions);
        GB_REQUIRE(profile.has_value());
        GB_REQUIRE(profile->dialect == sql::compiler::Dialect::MySQL);
        GB_REQUIRE(scriptDialect(mysqlMode.driver, versions) == sql::Dialect::MySQL);

        ConnectionProfile gbaseMode;
        gbaseMode.driver = DatabaseKind::GBase8s;
        gbaseMode.jdbcConnectionUrl = QStringLiteral(
            "jdbc:gbasedbt-sqli://127.0.0.1:9088/vote_db:GBASEDBTSERVER=gbase01;SQLMODE=GBASE");
        const auto gbaseVersions = compilerServerVersions(gbaseMode);
        const auto gbaseProfile = compilerProfileFor(gbaseMode.driver, gbaseVersions);
        GB_REQUIRE(gbaseProfile.has_value());
        GB_REQUIRE(gbaseProfile->dialect != sql::compiler::Dialect::MySQL);
        GB_REQUIRE(scriptDialect(gbaseMode.driver, gbaseVersions) == sql::Dialect::Informix);

        const char *ddl = R"sql(
CREATE TABLE activity_vote_record (
id bigint(20) unsigned NOT NULL AUTO_INCREMENT,
activity_id bigint(20) NOT NULL COMMENT '活动id',
type tinyint(2) NOT NULL COMMENT '类型 0-用户投票 1-增加投票 2-校准投票',
player_id bigint(20) NOT NULL COMMENT '候选人id',
user_id bigint(20) DEFAULT NULL COMMENT '用户id',
account_open_id varchar(120) DEFAULT NULL COMMENT '客户端用户id',
admin_info varchar(300) DEFAULT NULL COMMENT '管理员信息',
vote_number int(10) DEFAULT NULL COMMENT '票数',
channel_type tinyint(2) DEFAULT NULL,
channel_id bigint(20) DEFAULT NULL,
channel_name varchar(300) DEFAULT NULL COMMENT '渠道名',
ip varchar(300) DEFAULT NULL COMMENT 'ip',
device_id varchar(300) DEFAULT NULL COMMENT '设备号',
deleted tinyint(1) unsigned NOT NULL DEFAULT '0' COMMENT '是否删除：0正常，1删除',
created_date date DEFAULT NULL COMMENT '创建日',
created_at datetime DEFAULT CURRENT_TIMESTAMP,
xsb_tenant_id bigint(20) DEFAULT '0' COMMENT '县市报租户ID，微信无',
third_party_id bigint(20) DEFAULT '0' COMMENT '天目云租户ID，微信无',
batch_no bigint(20) NOT NULL DEFAULT '0' COMMENT '投票批次号',
PRIMARY KEY (id),
KEY idx_activityId_playerId (activity_id,player_id),
KEY idx_activityId_userId_createdDate (activity_id,user_id,created_date) USING BTREE,
KEY idx_batch_no (batch_no)
) COMMENT='投票记录表';
)sql";

        const auto compiled = sql::compiler::compile(profile->dialect, ddl);
        if (!compiled->syntaxValid || !compiled->diagnostics.empty()) {
            std::fprintf(stderr, "GBase8s MySQL DDL diagnostics (%zu):\n", compiled->diagnostics.size());
            for (const auto &d : compiled->diagnostics) {
                std::fprintf(stderr, "  [%d] %s\n", int(d.code), d.message.c_str());
            }
        }
        GB_REQUIRE(compiled->syntaxValid);
        GB_REQUIRE(compiled->diagnostics.empty());
    }

    std::printf("PASS: gbase8s_mysql_mode_and_temporal_test\n");
    return 0;
}

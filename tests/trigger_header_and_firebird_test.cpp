// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/extended_objects.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/trigger_metadata.hpp"
#include <QCoreApplication>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <cstdio>
#include <cstdlib>

using namespace quesail;

#define TRIG_REQUIRE(cond)                                                                          \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                    \
            std::abort();                                                                           \
        }                                                                                           \
    } while (false)

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);

    // 1. Firebird trigger type decoding: DML, Database, DDL, Unknown
    {
        const auto ins = decodeFirebirdTriggerType(1);
        TRIG_REQUIRE(ins.scope == TriggerScopeKind::Table);
        TRIG_REQUIRE(ins.timing == QStringLiteral("BEFORE"));
        TRIG_REQUIRE(ins.events == QStringList{QStringLiteral("INSERT")});
        TRIG_REQUIRE(!ins.readOnly);

        const auto multi = decodeFirebirdTriggerType(17);
        TRIG_REQUIRE(multi.scope == TriggerScopeKind::Table);
        TRIG_REQUIRE(multi.timing == QStringLiteral("BEFORE"));
        TRIG_REQUIRE((multi.events == QStringList{QStringLiteral("INSERT"), QStringLiteral("UPDATE")}));
        TRIG_REQUIRE(!multi.readOnly);

        const auto afterDel = decodeFirebirdTriggerType(6);
        TRIG_REQUIRE(afterDel.scope == TriggerScopeKind::Table);
        TRIG_REQUIRE(afterDel.timing == QStringLiteral("AFTER"));
        TRIG_REQUIRE(afterDel.events == QStringList{QStringLiteral("DELETE")});
        TRIG_REQUIRE(!afterDel.readOnly);

        const auto conn = decodeFirebirdTriggerType(8192);
        TRIG_REQUIRE(conn.scope == TriggerScopeKind::Database);
        TRIG_REQUIRE(conn.eventLabel == QStringLiteral("ON CONNECT"));
        TRIG_REQUIRE(!conn.readOnly);

        const auto disc = decodeFirebirdTriggerType(8193);
        TRIG_REQUIRE(disc.scope == TriggerScopeKind::Database);
        TRIG_REQUIRE(disc.eventLabel == QStringLiteral("ON DISCONNECT"));

        const auto txStart = decodeFirebirdTriggerType(8194);
        TRIG_REQUIRE(txStart.scope == TriggerScopeKind::Database);
        TRIG_REQUIRE(txStart.eventLabel == QStringLiteral("ON TRANSACTION START"));

        const auto txCommit = decodeFirebirdTriggerType(8195);
        TRIG_REQUIRE(txCommit.scope == TriggerScopeKind::Database);
        TRIG_REQUIRE(txCommit.eventLabel == QStringLiteral("ON TRANSACTION COMMIT"));

        const auto txRollback = decodeFirebirdTriggerType(8196);
        TRIG_REQUIRE(txRollback.scope == TriggerScopeKind::Database);
        TRIG_REQUIRE(txRollback.eventLabel == QStringLiteral("ON TRANSACTION ROLLBACK"));

        const auto ddlAny = decodeFirebirdTriggerType(16384);
        TRIG_REQUIRE(ddlAny.scope == TriggerScopeKind::Ddl);
        TRIG_REQUIRE(ddlAny.readOnly);
        TRIG_REQUIRE(ddlAny.eventLabel.contains(QStringLiteral("DDL")));

        const auto ddlCreateTbl = decodeFirebirdTriggerType(16387);
        TRIG_REQUIRE(ddlCreateTbl.scope == TriggerScopeKind::Ddl);
        TRIG_REQUIRE(ddlCreateTbl.readOnly);
        TRIG_REQUIRE(ddlCreateTbl.eventLabel == QStringLiteral("AFTER CREATE TABLE"));

        const auto unknownZero = decodeFirebirdTriggerType(0);
        TRIG_REQUIRE(unknownZero.scope == TriggerScopeKind::Unknown);
        TRIG_REQUIRE(unknownZero.readOnly);

        const auto unknownGap = decodeFirebirdTriggerType(9000);
        TRIG_REQUIRE(unknownGap.scope == TriggerScopeKind::Unknown);
        TRIG_REQUIRE(unknownGap.readOnly);
    }

    // 2. Firebird capabilities (version gated SQL SECURITY)
    {
        const auto fb3 = triggerCapabilities(DatabaseKind::Firebird, QStringLiteral("3.0.10"));
        TRIG_REQUIRE(fb3.structuredHeader);
        TRIG_REQUIRE(fb3.supportsDatabaseScope);
        TRIG_REQUIRE(fb3.supportsPosition);
        TRIG_REQUIRE(fb3.supportsActiveToggleInHeader);
        TRIG_REQUIRE(fb3.supportsComment);
        TRIG_REQUIRE(!fb3.supportsSqlSecurity);
        TRIG_REQUIRE(fb3.defaultBodyMode);

        const auto fb4 = triggerCapabilities(DatabaseKind::Firebird, QStringLiteral("V4.0.4"));
        TRIG_REQUIRE(fb4.supportsSqlSecurity);
    }

    // 3. Firebird parse + compose round-trips (FOR / ON / DB / SQL SECURITY / multiline)
    {
        const QString forDdl = QStringLiteral(
            "CREATE OR ALTER TRIGGER TRG_ORD_BI FOR ORDERS\n"
            "INACTIVE BEFORE INSERT OR UPDATE POSITION 5\n"
            "SQL SECURITY DEFINER\n"
            "AS\n"
            "BEGIN\n"
            "    IF (NEW.ID IS NULL) THEN\n"
            "        NEW.ID = 1;\n"
            "END");
        TriggerHeaderSpec spec;
        QString err;
        TRIG_REQUIRE(parseFirebirdTriggerDdl(forDdl, spec, &err));
        TRIG_REQUIRE(spec.scope == TriggerScopeKind::Table);
        TRIG_REQUIRE(spec.name == QStringLiteral("TRG_ORD_BI"));
        TRIG_REQUIRE(spec.tableName == QStringLiteral("ORDERS"));
        TRIG_REQUIRE(!spec.active);
        TRIG_REQUIRE(spec.timing == QStringLiteral("BEFORE"));
        TRIG_REQUIRE((spec.events == QStringList{QStringLiteral("INSERT"), QStringLiteral("UPDATE")}));
        TRIG_REQUIRE(spec.position == 5);
        TRIG_REQUIRE(spec.sqlSecurity == TriggerSqlSecurity::Definer);
        TRIG_REQUIRE(spec.body.contains(QStringLiteral("NEW.ID = 1;")));

        const QString composed = composeFirebirdTriggerDdl(spec, true);
        TRIG_REQUIRE(composed.startsWith(QStringLiteral("CREATE OR ALTER TRIGGER")));
        TRIG_REQUIRE(composed.contains(QStringLiteral("FOR \"ORDERS\"")));
        TRIG_REQUIRE(composed.contains(QStringLiteral("INACTIVE BEFORE INSERT OR UPDATE POSITION 5")));
        TRIG_REQUIRE(composed.contains(QStringLiteral("SQL SECURITY DEFINER")));

        const QString onDdl = QStringLiteral(
            "CREATE TRIGGER TRG_LEGACY ACTIVE\n"
            "AFTER DELETE POSITION 2 ON ITEMS\n"
            "AS\nBEGIN\n    POST_EVENT 'DEL';\nEND");
        TriggerHeaderSpec onSpec;
        TRIG_REQUIRE(parseFirebirdTriggerDdl(onDdl, onSpec, &err));
        TRIG_REQUIRE(onSpec.scope == TriggerScopeKind::Table);
        TRIG_REQUIRE(onSpec.tableName == QStringLiteral("ITEMS"));
        TRIG_REQUIRE(onSpec.timing == QStringLiteral("AFTER"));
        TRIG_REQUIRE(onSpec.events == QStringList{QStringLiteral("DELETE")});
        TRIG_REQUIRE(onSpec.position == 2);
        TRIG_REQUIRE(onSpec.active);

        const QString dbDdl = QStringLiteral(
            "CREATE OR ALTER TRIGGER TRG_TX_RB\n"
            "ACTIVE ON TRANSACTION ROLLBACK POSITION 10\n"
            "SQL SECURITY INVOKER\n"
            "AS\nBEGIN\n    INSERT INTO AUDIT_LOG VALUES (1);\nEND");
        TriggerHeaderSpec dbSpec;
        TRIG_REQUIRE(parseFirebirdTriggerDdl(dbDdl, dbSpec, &err));
        TRIG_REQUIRE(dbSpec.scope == TriggerScopeKind::Database);
        TRIG_REQUIRE(dbSpec.events == QStringList{QStringLiteral("ON TRANSACTION ROLLBACK")});
        TRIG_REQUIRE(dbSpec.position == 10);
        TRIG_REQUIRE(dbSpec.sqlSecurity == TriggerSqlSecurity::Invoker);

        const QString dbComposed = composeFirebirdTriggerDdl(dbSpec, false);
        TRIG_REQUIRE(dbComposed.startsWith(QStringLiteral("CREATE TRIGGER")));
        TRIG_REQUIRE(dbComposed.contains(QStringLiteral("ON TRANSACTION ROLLBACK POSITION 10")));
        TRIG_REQUIRE(dbComposed.contains(QStringLiteral("SQL SECURITY INVOKER")));

        CatalogNode n;
        n.object = QStringLiteral("new_db_trg");
        const QString dbTpl = firebirdTriggerTemplate(n, true);
        TRIG_REQUIRE(dbTpl.contains(QStringLiteral("ON CONNECT")));
        n.key = QStringLiteral("ORDERS");
        const QString tblTpl = firebirdTriggerTemplate(n, false);
        TRIG_REQUIRE(tblTpl.contains(QStringLiteral("FOR \"ORDERS\"")));
    }

    // 4. Cross-database parseTriggerHeader / composeTriggerDdl & complex clause fallback
    {
        TriggerHeaderSpec pg;
        const QString pgSql = QStringLiteral(
            "CREATE TRIGGER trg_u BEFORE INSERT OR UPDATE ON public.users\n"
            "FOR EACH ROW EXECUTE FUNCTION public.fn_u();");
        TRIG_REQUIRE(parseTriggerHeader(DatabaseKind::PostgreSQL, pgSql,
                                        QJsonObject{{QStringLiteral("state"), QStringLiteral("A")},
                                                    {QStringLiteral("comment"), QStringLiteral("audit")}},
                                        pg));
        TRIG_REQUIRE(pg.bodyEditable);
        TRIG_REQUIRE(pg.timing == QStringLiteral("BEFORE"));
        TRIG_REQUIRE((pg.events == QStringList{QStringLiteral("INSERT"), QStringLiteral("UPDATE")}));
        TRIG_REQUIRE(pg.orientation == QStringLiteral("ROW"));
        TRIG_REQUIRE(pg.activationMode == QStringLiteral("A"));
        TRIG_REQUIRE(pg.comment == QStringLiteral("audit"));

        const QString pgOut = composeTriggerDdl(DatabaseKind::PostgreSQL, pg, true);
        TRIG_REQUIRE(pgOut.contains(QStringLiteral("BEFORE INSERT OR UPDATE ON \"public\".\"users\"")));

        // Complex WHEN clause must disable body-only mode safely
        TriggerHeaderSpec pgComplex;
        const QString pgWhen = QStringLiteral(
            "CREATE TRIGGER trg_w BEFORE UPDATE ON public.users\n"
            "FOR EACH ROW WHEN (OLD.name IS DISTINCT FROM NEW.name)\n"
            "EXECUTE FUNCTION public.fn_w();");
        TRIG_REQUIRE(parseTriggerHeader(DatabaseKind::PostgreSQL, pgWhen, QJsonObject{}, pgComplex));
        TRIG_REQUIRE(!pgComplex.bodyEditable);

        TriggerHeaderSpec mysqlComplex;
        const QString mysqlFollows = QStringLiteral(
            "CREATE TRIGGER trg_m BEFORE INSERT ON orders\n"
            "FOR EACH ROW FOLLOWS trg_prev\n"
            "BEGIN SET NEW.x = 1; END");
        TRIG_REQUIRE(parseTriggerHeader(DatabaseKind::MySQL, mysqlFollows, QJsonObject{}, mysqlComplex));
        TRIG_REQUIRE(!mysqlComplex.bodyEditable);

        TriggerHeaderSpec ms;
        const QString msSql = QStringLiteral(
            "ALTER TRIGGER dbo.trg_o ON dbo.orders\n"
            "AFTER INSERT, DELETE\n"
            "AS\nBEGIN\n    SET NOCOUNT ON;\nEND");
        TRIG_REQUIRE(parseTriggerHeader(DatabaseKind::SQLServer, msSql, QJsonObject{}, ms));
        TRIG_REQUIRE(ms.bodyEditable);
        TRIG_REQUIRE(ms.timing == QStringLiteral("AFTER"));
        TRIG_REQUIRE((ms.events == QStringList{QStringLiteral("INSERT"), QStringLiteral("DELETE")}));
        TRIG_REQUIRE(composeTriggerDdl(DatabaseKind::SQLServer, ms, true)
                         .startsWith(QStringLiteral("ALTER TRIGGER")));

        TriggerHeaderSpec ora;
        const QString oraSql = QStringLiteral(
            "CREATE OR REPLACE TRIGGER HR.TRG_EMP\n"
            "BEFORE INSERT ON HR.EMPLOYEES\n"
            "FOR EACH ROW\n"
            "BEGIN\n    NULL;\nEND;");
        TRIG_REQUIRE(parseTriggerHeader(DatabaseKind::Oracle, oraSql, QJsonObject{}, ora));
        TRIG_REQUIRE(ora.bodyEditable);
        TRIG_REQUIRE(ora.tableName == QStringLiteral("EMPLOYEES"));

        TriggerHeaderSpec db2;
        const QString db2Sql = QStringLiteral(
            "CREATE TRIGGER S.T1 AFTER INSERT ON S.EMP\n"
            "FOR EACH ROW\n"
            "BEGIN ATOMIC SET X = 1; END");
        TRIG_REQUIRE(parseTriggerHeader(DatabaseKind::Db2, db2Sql, QJsonObject{}, db2));
        TRIG_REQUIRE(db2.bodyEditable);

        TriggerHeaderSpec sqlite;
        const QString sqliteSql = QStringLiteral(
            "CREATE TRIGGER trg_sq AFTER INSERT ON items\n"
            "FOR EACH ROW\n"
            "BEGIN SELECT 1; END;");
        TRIG_REQUIRE(parseTriggerHeader(DatabaseKind::SQLite, sqliteSql, QJsonObject{}, sqlite));
        TRIG_REQUIRE(sqlite.bodyEditable);
    }

    // 5. Comment SQL builders (Firebird, PG, Db2, SQL Server)
    {
        CatalogNode node;
        node.object = QStringLiteral("TRG_A");
        node.schema = QStringLiteral("public");

        TRIG_REQUIRE(triggerCommentSql(DatabaseKind::Firebird, node, {}, {},
                                       QStringLiteral("it's ok"), false) ==
                     QStringLiteral("COMMENT ON TRIGGER \"TRG_A\" IS 'it''s ok'"));
        TRIG_REQUIRE(triggerCommentSql(DatabaseKind::Firebird, node, {}, {}, QString{}, true) ==
                     QStringLiteral("COMMENT ON TRIGGER \"TRG_A\" IS NULL"));

        TRIG_REQUIRE(triggerCommentSql(DatabaseKind::PostgreSQL, node, QStringLiteral("public"),
                                       QStringLiteral("orders"), QStringLiteral("note"), false)
                         .contains(QStringLiteral("COMMENT ON TRIGGER \"TRG_A\" ON \"public\".\"orders\" IS")));
        TRIG_REQUIRE(triggerCommentSql(DatabaseKind::PostgreSQL, node, QStringLiteral("public"),
                                       QStringLiteral("orders"), QString{}, true)
                         .endsWith(QStringLiteral("IS NULL")));

        TRIG_REQUIRE(triggerCommentSql(DatabaseKind::Db2, node, {}, {},
                                       QStringLiteral("db2 note"), false)
                         .contains(QStringLiteral("COMMENT ON TRIGGER")));

        node.schema = QStringLiteral("dbo");
        const QString msAdd = triggerCommentSql(DatabaseKind::SQLServer, node, QStringLiteral("dbo"),
                                                QStringLiteral("orders"), QStringLiteral("hi"), false);
        TRIG_REQUIRE(msAdd.contains(QStringLiteral("sp_addextendedproperty")));
        const QString msUpd = triggerCommentSql(DatabaseKind::SQLServer, node, QStringLiteral("dbo"),
                                                QStringLiteral("orders"), QStringLiteral("hi2"), true);
        TRIG_REQUIRE(msUpd.contains(QStringLiteral("sp_updateextendedproperty")));
        const QString msDrop = triggerCommentSql(DatabaseKind::SQLServer, node, QStringLiteral("dbo"),
                                                 QStringLiteral("orders"), QString{}, true);
        TRIG_REQUIRE(msDrop.contains(QStringLiteral("sp_dropextendedproperty")));
        TRIG_REQUIRE(triggerCommentSql(DatabaseKind::SQLServer, node, QStringLiteral("dbo"),
                                       QStringLiteral("orders"), QString{}, false).isEmpty());
    }

    // 6. Trigger toggle parity (P2)
    {
        for (DatabaseKind k : {DatabaseKind::Firebird, DatabaseKind::SapHana, DatabaseKind::GreatSql,
                               DatabaseKind::GoldenDb, DatabaseKind::Teradata, DatabaseKind::XuguDb,
                               DatabaseKind::Oscar, DatabaseKind::PostgreSQL, DatabaseKind::Oracle,
                               DatabaseKind::SQLServer}) {
            TRIG_REQUIRE(supportsTriggerToggle(k));
        }
        CatalogNode n;
        n.object = QStringLiteral("trg_1");
        n.database = QStringLiteral("app_db");
        n.schema = QStringLiteral("S");
        n.key = QStringLiteral("T");
        TRIG_REQUIRE(triggerToggleSql(DatabaseKind::Firebird, n, false).contains(QStringLiteral("INACTIVE")));
        TRIG_REQUIRE(triggerToggleSql(DatabaseKind::SapHana, n, true).contains(QStringLiteral("ENABLE TRIGGER")));
        TRIG_REQUIRE(triggerToggleSql(DatabaseKind::GreatSql, n, false).contains(QStringLiteral("DISABLE")));
        TRIG_REQUIRE(triggerToggleSql(DatabaseKind::Teradata, n, true).contains(QStringLiteral("ENABLED")));
        TRIG_REQUIRE(triggerToggleSql(DatabaseKind::XuguDb, n, false).contains(QStringLiteral("DISABLE")));
        TRIG_REQUIRE(triggerToggleSql(DatabaseKind::Oscar, n, true).contains(QStringLiteral("ENABLE")));
    }

    // 7. Extended objects P2: SQL Server ddlTrigger & PG eventTrigger edit scripts
    {
        TRIG_REQUIRE(supportsExtendedObjectEdit(DatabaseKind::SQLServer, QStringLiteral("ddlTrigger")));
        ConnectionProfile msProf;
        msProf.driver = DatabaseKind::SQLServer;
        CatalogNode ddlNode;
        ddlNode.kind = QStringLiteral("ddlTrigger");
        ddlNode.object = QStringLiteral("trg_ddl_audit");
        const QString ddlEdit = extendedObjectEditScript(msProf, ddlNode,
            QStringLiteral("CREATE TRIGGER trg_ddl_audit ON DATABASE FOR CREATE_TABLE AS BEGIN END"));
        TRIG_REQUIRE(ddlEdit.startsWith(QStringLiteral("ALTER TRIGGER ")));

        ConnectionProfile pgProf;
        pgProf.driver = DatabaseKind::PostgreSQL;
        CatalogNode evtNode;
        evtNode.kind = QStringLiteral("eventTrigger");
        evtNode.object = QStringLiteral("evt_audit");
        const QString evtEdit = extendedObjectEditScript(pgProf, evtNode, QString{});
        TRIG_REQUIRE(evtEdit.contains(QStringLiteral("ENABLE ALWAYS")));
        TRIG_REQUIRE(evtEdit.contains(QStringLiteral("COMMENT ON EVENT TRIGGER")));
    }

    std::printf("PASS: trigger_header_and_firebird_test\n");
    return 0;
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "generation_rules.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "jdbc_catalog_gauss.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"
#include "sqlite_fixture.hpp"

#include <QDateTime>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>
#include <functional>

using namespace quesail;
using namespace quesail::generation;

class DataGenerationTypesTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { quesail::installDatagenRuntimeHooks(); }
    void domainOverNumericWithCheckGeneratesPositiveValues() {
        TableDefinition table;
        table.node.kind = QStringLiteral("table");
        table.node.schema = QStringLiteral("public");
        table.node.object = QStringLiteral("orders");

        TableColumn amount;
        amount.name = QStringLiteral("total_amount");
        amount.type = QStringLiteral("positive_amount");
        amount.nullable = false;
        amount.resolvedBaseType = QStringLiteral("numeric(12,2)");
        amount.domainCheckExpression = QStringLiteral("(VALUE > (0)::numeric)");
        table.columns.append(amount);

        // Test both PostgreSQL/openGauss pg_get_constraintdef cast forms directly.
        TableColumn castAmount = amount;
        castAmount.domainCheckExpression = QStringLiteral("(VALUE > (0)::numeric)");
        const auto castBounds1 = decimalCheckBounds(
            table, castAmount.name, 2, {std::numeric_limits<qint64>::min(), std::numeric_limits<qint64>::max()},
            castAmount.domainCheckExpression);
        QCOMPARE(castBounds1.min, qint64(1));

        castAmount.domainCheckExpression = QStringLiteral("(VALUE > '0'::numeric)");
        const auto castBounds2 = decimalCheckBounds(
            table, castAmount.name, 2, {std::numeric_limits<qint64>::min(), std::numeric_limits<qint64>::max()},
            castAmount.domainCheckExpression);
        QCOMPARE(castBounds2.min, qint64(1));

        castAmount.domainCheckExpression = QStringLiteral("(VALUE >= '0.05'::numeric)");
        const auto castBounds3 = decimalCheckBounds(
            table, castAmount.name, 2, {std::numeric_limits<qint64>::min(), std::numeric_limits<qint64>::max()},
            castAmount.domainCheckExpression);
        QCOMPARE(castBounds3.min, qint64(5));

        TableColumn cleanAmount = amount;
        cleanAmount.domainCheckExpression = QStringLiteral("(VALUE > (0)::numeric)");
        table.columns[0] = cleanAmount;

        // Read-only catalog metadata must NOT affect DDL diff equality.
        TableColumn plain;
        plain.name = amount.name;
        plain.type = amount.type;
        plain.nullable = amount.nullable;
        QCOMPARE(plain, cleanAmount);

        for (DatabaseKind kind : {DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss,
                                  DatabaseKind::Kingbase, DatabaseKind::GaussDb}) {
            const auto ft = fieldType(cleanAmount, kind);
            QCOMPARE(ft.family, Family::Decimal);
            QCOMPARE(ft.precision, 12);
            QCOMPARE(ft.scale, 2);

            const auto rules = suggestedGenerationRules(table, kind);
            const auto ruleObj = rules.value(QStringLiteral("total_amount")).toObject();
            QCOMPARE(ruleObj.value(QStringLiteral("kind")).toString(), QStringLiteral("number"));

            const auto bounds = decimalCheckBounds(table, cleanAmount.name, 2,
                                                   decimalBounds(ft, 2), cleanAmount.domainCheckExpression);
            QCOMPARE(bounds.min, qint64(1));

            auto rule = prepareRule(cleanAmount, ft, kind, {}, ruleObj, {}, bounds);
            Random rng(42);
            for (int i = 0; i < 32; ++i) {
                const QString v = rule.generate(i, rng).toString();
                bool ok = false;
                const double d = v.toDouble(&ok);
                QVERIFY2(ok && d > 0.0, qPrintable(v));
            }
        }
    }

    void domainOverIntegerWithRangeCheck() {
        TableDefinition table;
        TableColumn score;
        score.name = QStringLiteral("score");
        score.type = QStringLiteral("valid_score");
        score.nullable = false;
        score.resolvedBaseType = QStringLiteral("integer");
        score.domainCheckExpression = QStringLiteral("VALUE >= 10 AND VALUE <= 50");
        table.columns.append(score);

        const auto ft = fieldType(score, DatabaseKind::Firebird);
        QCOMPARE(ft.family, Family::Integer);
        const auto bounds = checkBounds(table, score.name, integerBounds(ft, DatabaseKind::Firebird),
                                        score.domainCheckExpression);
        QCOMPARE(bounds.min, qint64(10));
        QCOMPARE(bounds.max, qint64(50));

        const auto rules = suggestedGenerationRules(table, DatabaseKind::Firebird);
        const auto ruleObj = rules.value(QStringLiteral("score")).toObject();
        QCOMPARE(ruleObj.value(QStringLiteral("kind")).toString(), QStringLiteral("number"));
        auto rule = prepareRule(score, ft, DatabaseKind::Firebird, bounds, ruleObj);
        Random rng(7);
        for (int i = 0; i < 32; ++i) {
            const qint64 v = rule.generate(i, rng).toLongLong();
            QVERIFY(v >= 10 && v <= 50);
        }
    }

    void enumWorksAcrossPostgresMySqlAndClickHouse() {
        TableDefinition pgTable;
        TableColumn status;
        status.name = QStringLiteral("status");
        status.type = QStringLiteral("order_status");
        status.nullable = false;
        status.enumValues = QStringList{QStringLiteral("pending"), QStringLiteral("paid"), QStringLiteral("shipped")};
        pgTable.columns.append(status);

        for (DatabaseKind kind : {DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss,
                                  DatabaseKind::Kingbase, DatabaseKind::MySQL, DatabaseKind::DuckDb}) {
            const auto ft = fieldType(status, kind);
            QCOMPARE(ft.family, Family::Enum);
            QVERIFY(requiresEnumRule(status, ft, kind));
            const auto rules = suggestedGenerationRules(pgTable, kind);
            QCOMPARE(rules.value(QStringLiteral("status")).toObject().value(QStringLiteral("kind")).toString(),
                     QStringLiteral("enum"));
            auto rule = prepareRule(status, ft, kind, {}, rules.value(QStringLiteral("status")).toObject());
            Random rng(99);
            for (int i = 0; i < 20; ++i)
                QVERIFY(status.enumValues.contains(rule.generate(i, rng).toString()));
        }

        // ClickHouse Nullable(Enum8(...))
        TableColumn chEnum;
        chEnum.name = QStringLiteral("state");
        chEnum.type = QStringLiteral("Nullable(Enum8('ok' = 1, 'err' = 2))");
        const auto chFt = fieldType(chEnum, DatabaseKind::ClickHouse);
        QCOMPARE(chFt.family, Family::Enum);
        QCOMPARE(chFt.enumValues, (QStringList{QStringLiteral("ok"), QStringLiteral("err")}));
    }

    void compositeAndStructGeneration() {
        TableColumnCompositeField city;
        city.name = QStringLiteral("city");
        city.type = QStringLiteral("text");
        TableColumnCompositeField zip;
        zip.name = QStringLiteral("zip");
        zip.type = QStringLiteral("integer");

        TableColumn addr;
        addr.name = QStringLiteral("shipping_address");
        addr.type = QStringLiteral("address_type");
        addr.nullable = true;
        addr.compositeFields.append(city);
        addr.compositeFields.append(zip);

        TableDefinition tbl;
        tbl.columns.append(addr);
        // Nullable composite defaults to NULL.
        QCOMPARE(suggestedGenerationRules(tbl, DatabaseKind::PostgreSQL)
                     .value(QStringLiteral("shipping_address")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("null"));

        // Non-null composite defaults to auto and yields valid PG composite literal.
        tbl.columns[0].nullable = false;
        const auto notNullRules = suggestedGenerationRules(tbl, DatabaseKind::PostgreSQL);
        QCOMPARE(notNullRules.value(QStringLiteral("shipping_address")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("auto"));
        const auto ft = fieldType(tbl.columns[0], DatabaseKind::PostgreSQL);
        auto rule = prepareRule(tbl.columns[0], ft, DatabaseKind::PostgreSQL, {},
                                notNullRules.value(QStringLiteral("shipping_address")).toObject());
        Random rng(5);
        const QString pgVal = rule.generate(0, rng).toString();
        QVERIFY2(pgVal.startsWith(QLatin1Char('(')) && pgVal.endsWith(QLatin1Char(')')) && pgVal.contains(QLatin1Char(',')),
                 qPrintable(pgVal));

        // DuckDB inline STRUCT(...)
        TableColumn duckStruct;
        duckStruct.name = QStringLiteral("meta");
        duckStruct.type = QStringLiteral("STRUCT(city VARCHAR, zip INT)");
        duckStruct.nullable = false;
        const auto dFt = fieldType(duckStruct, DatabaseKind::DuckDb);
        QCOMPARE(dFt.family, Family::Composite);
        QCOMPARE(dFt.compositeFields.size(), 2);
        auto dRule = prepareRule(duckStruct, dFt, DatabaseKind::DuckDb, {},
                                 QJsonObject{{QStringLiteral("kind"), QStringLiteral("auto")}});
        const QString dVal = dRule.generate(0, rng).toString();
        QVERIFY2(dVal.startsWith(QLatin1Char('{')) && dVal.contains(QStringLiteral("'city':")), qPrintable(dVal));
    }

    void universalSpecialTypesAutoGenerate() {
        Random rng(123);
        const QList<QPair<QString, Family>> cases{
            {QStringLiteral("uuid"), Family::Uuid},
            {QStringLiteral("uniqueidentifier"), Family::Uuid},
            {QStringLiteral("json"), Family::Json},
            {QStringLiteral("jsonb"), Family::Json},
            {QStringLiteral("variant"), Family::Json},
            {QStringLiteral("xml"), Family::Xml},
            {QStringLiteral("xmltype"), Family::Xml},
            {QStringLiteral("inet"), Family::Inet},
            {QStringLiteral("cidr"), Family::Inet},
            {QStringLiteral("macaddr"), Family::Inet},
            {QStringLiteral("interval"), Family::Interval},
            {QStringLiteral("duration"), Family::Interval},
            {QStringLiteral("year"), Family::Year},
            {QStringLiteral("text[]"), Family::Array},
            {QStringLiteral("_int4"), Family::Array},
            {QStringLiteral("ARRAY<INT>"), Family::Array},
            {QStringLiteral("set('a','b','c')"), Family::Set},
            {QStringLiteral("UBIGINT"), Family::Integer},
            {QStringLiteral("HUGEINT"), Family::Integer},
        };
        for (const auto &c : cases) {
            TableColumn col;
            col.name = QStringLiteral("col");
            col.type = c.first;
            col.nullable = false;
            const auto ft = fieldType(col, DatabaseKind::PostgreSQL);
            QCOMPARE(ft.family, c.second);
            if (isAutoGeneratableFamily(ft.family)) {
                auto rule = prepareRule(col, ft, DatabaseKind::PostgreSQL, {},
                                        QJsonObject{{QStringLiteral("kind"), QStringLiteral("auto")}});
                QVERIFY2(!rule.generate(0, rng).toString().isEmpty(), qPrintable(c.first));
            }
        }

        // ClickHouse wrapped types
        TableColumn chArr;
        chArr.name = QStringLiteral("tags");
        chArr.type = QStringLiteral("Array(LowCardinality(String))");
        QCOMPARE(fieldType(chArr, DatabaseKind::ClickHouse).family, Family::Array);

        TableColumn chDec;
        chDec.name = QStringLiteral("price");
        chDec.type = QStringLiteral("Decimal64(4)");
        const auto chDecFt = fieldType(chDec, DatabaseKind::ClickHouse);
        QCOMPARE(chDecFt.family, Family::Decimal);
        QCOMPARE(chDecFt.scale, 4);

        TableColumn chDt;
        chDt.name = QStringLiteral("ts");
        chDt.type = QStringLiteral("DateTime64(3)");
        QCOMPARE(fieldType(chDt, DatabaseKind::ClickHouse).family, Family::DateTime);
    }

    void safeSqlCastTypeValidation() {
        QVERIFY(isSafeSqlCastType(QStringLiteral("positive_amount")));
        QVERIFY(isSafeSqlCastType(QStringLiteral("public.order_status")));
        QVERIFY(isSafeSqlCastType(QStringLiteral("\"my schema\".\"order_status\"")));
        QVERIFY(isSafeSqlCastType(QStringLiteral("numeric(12,2)")));
        QVERIFY(isSafeSqlCastType(QStringLiteral("character varying(50)[]")));
        QVERIFY(isSafeSqlCastType(QStringLiteral("timestamp with time zone")));
        QVERIFY(!isSafeSqlCastType(QStringLiteral("text; DROP TABLE x")));
        QVERIFY(!isSafeSqlCastType(QStringLiteral("text -- comment")));
        QVERIFY(!isSafeSqlCastType(QStringLiteral("")));
    }

    void sqlServerAliasTypeResolution() {
        TableColumn col;
        col.name = QStringLiteral("code");
        col.type = QStringLiteral("dbo.CountryCode");
        col.resolvedBaseType = QStringLiteral("varchar(10)");
        col.nullable = false;
        const auto ft = fieldType(col, DatabaseKind::SQLServer);
        QCOMPARE(ft.family, Family::Text);
        QCOMPARE(ft.width, 10);
    }

    void previewRejectsNotNullWithoutDefault() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE req_tbl(id INTEGER PRIMARY KEY, name TEXT NOT NULL)"),
                            {}, token).error.isEmpty());

        TableTask task;
        task.action = TableAction::GenerateData;
        task.node.kind = QStringLiteral("table");
        task.node.schema = QStringLiteral("main");
        task.node.object = QStringLiteral("req_tbl");
        task.generation.size = QStringLiteral("5");
        task.generation.preview = true;
        task.generationRules = QJsonObject{
            {QStringLiteral("id"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("default")}}},
            {QStringLiteral("name"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("default")}}}
        };
        const auto outcome = runTableTask(profile, task, token);
        QVERIFY(!outcome.error.isEmpty());
        QVERIFY2(outcome.error.contains(QStringLiteral("name")), qPrintable(outcome.error));
    }

    void checkInAndPgAnyArrayAndLengthInference() {
        TableDefinition tbl;
        TableColumn status;
        status.name = QStringLiteral("status");
        status.type = QStringLiteral("varchar(20)");
        status.nullable = false;
        tbl.columns.append(status);

        TableObject chkIn;
        chkIn.kind = TableObjectKind::Check;
        chkIn.enabled = true;
        chkIn.expression = QStringLiteral("status IN ('pending', 'paid', 'closed')");
        tbl.objects.append(chkIn);

        QCOMPARE(checkChoiceValues(tbl, QStringLiteral("status")),
                 (QStringList{QStringLiteral("pending"), QStringLiteral("paid"), QStringLiteral("closed")}));
        const auto inRules = suggestedGenerationRules(tbl, DatabaseKind::MySQL);
        QCOMPARE(inRules.value(QStringLiteral("status")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("choice"));
        QVERIFY(inRules.value(QStringLiteral("status")).toObject().value(QStringLiteral("value")).toString().contains(QStringLiteral("paid@")));

        // PostgreSQL / openGauss decompiled ANY(ARRAY[...])
        tbl.objects[0].expression = QStringLiteral(
            "((status)::text = ANY ((ARRAY['draft'::character varying, 'published'::character varying])::text[]))");
        QCOMPARE(checkChoiceValues(tbl, QStringLiteral("status")),
                 (QStringList{QStringLiteral("draft"), QStringLiteral("published")}));

        // char_length CHECK bounds
        TableColumn code;
        code.name = QStringLiteral("code");
        code.type = QStringLiteral("varchar(20)");
        code.nullable = false;
        tbl.columns.append(code);
        TableObject lenChk;
        lenChk.kind = TableObjectKind::Check;
        lenChk.enabled = true;
        lenChk.expression = QStringLiteral("char_length(code) >= 6 AND char_length(code) <= 10");
        tbl.objects.append(lenChk);
        const auto lb = checkLengthBounds(tbl, QStringLiteral("code"));
        QVERIFY(lb.has_value());
        QCOMPARE(lb->first, 6);
        QCOMPARE(lb->second, 10);
        const auto codeRule = suggestedGenerationRules(tbl, DatabaseKind::PostgreSQL).value(QStringLiteral("code")).toObject();
        QCOMPARE(codeRule.value(QStringLiteral("value")).toString(), QStringLiteral("[A-Z0-9]{6,10}"));
    }

    void smartSemanticFakerAndWidthSafety() {
        TableDefinition tbl;
        auto addCol = [&](const QString &name, const QString &type) {
            TableColumn c;
            c.name = name;
            c.type = type;
            c.nullable = false;
            tbl.columns.append(c);
        };
        addCol(QStringLiteral("email"), QStringLiteral("varchar(100)"));
        addCol(QStringLiteral("short_email"), QStringLiteral("varchar(10)"));
        addCol(QStringLiteral("phone"), QStringLiteral("varchar(20)"));
        addCol(QStringLiteral("avatar_url"), QStringLiteral("varchar(255)"));
        addCol(QStringLiteral("client_ip"), QStringLiteral("varchar(45)"));
        addCol(QStringLiteral("trace_id"), QStringLiteral("varchar(64)"));
        addCol(QStringLiteral("city"), QStringLiteral("varchar(40)"));
        addCol(QStringLiteral("shipping_address"), QStringLiteral("varchar(200)"));
        addCol(QStringLiteral("company_name"), QStringLiteral("varchar(100)"));
        addCol(QStringLiteral("is_active"), QStringLiteral("tinyint"));

        const auto rules = suggestedGenerationRules(tbl, DatabaseKind::MySQL);
        QCOMPARE(rules.value(QStringLiteral("email")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("email"));
        // Width safety: varchar(10) must NOT pick email semantic generator!
        QCOMPARE(rules.value(QStringLiteral("short_email")).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("regex"));
        QCOMPARE(rules.value(QStringLiteral("phone")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("phone"));
        QCOMPARE(rules.value(QStringLiteral("avatar_url")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("url"));
        QCOMPARE(rules.value(QStringLiteral("client_ip")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("ipv4"));
        QCOMPARE(rules.value(QStringLiteral("trace_id")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("uuid"));
        QCOMPARE(rules.value(QStringLiteral("city")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("city"));
        QCOMPARE(rules.value(QStringLiteral("shipping_address")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("address"));
        QCOMPARE(rules.value(QStringLiteral("company_name")).toObject().value(QStringLiteral("value")).toString(), QStringLiteral("company"));
        QCOMPARE(rules.value(QStringLiteral("is_active")).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("choice"));

        // Verify semantic generator output formats
        Random rng(77);
        const auto emailFt = fieldType(tbl.columns[0], DatabaseKind::MySQL);
        auto emailRule = prepareRule(tbl.columns[0], emailFt, DatabaseKind::MySQL, {},
                                     rules.value(QStringLiteral("email")).toObject());
        QVERIFY(emailRule.generate(0, rng).toString().contains(QStringLiteral("@example.com")));
    }

    void selfReferencingTreeTableTwoPhaseGeneration() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        QVERIFY(db->execute(QStringLiteral("PRAGMA foreign_keys = ON"), {}, token).error.isEmpty());
        QVERIFY(db->execute(
            QStringLiteral("CREATE TABLE dept (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
                           "parent_id INTEGER NULL REFERENCES dept(id))"),
            {}, token).error.isEmpty());

        TableTask task;
        task.action = TableAction::GenerateData;
        task.node.kind = QStringLiteral("table");
        task.node.schema = QStringLiteral("main");
        task.node.object = QStringLiteral("dept");
        task.generation.size = QStringLiteral("20");
        task.generation.seed = 42;
        const auto def = readTableDefinition(*db, profile, task.node, token);
        task.generationRules = suggestedGenerationRules(def, profile.driver);
        QCOMPARE(task.generationRules.value(QStringLiteral("parent_id")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("foreign"));

        // Preview works on empty self-referencing table
        task.generation.preview = true;
        const auto prev = runTableTask(profile, task, token);
        QVERIFY2(prev.error.isEmpty(), qPrintable(prev.error));

        // Real two-phase generation inserts roots then children with valid FK references
        task.generation.preview = false;
        const auto run = runTableTask(profile, task, token);
        QVERIFY2(run.applied && run.error.isEmpty(), qPrintable(run.error));
        QCOMPARE(run.rows, qint64(20));
        const auto stats = db->execute(
            QStringLiteral("SELECT count(*), sum(CASE WHEN parent_id IS NULL THEN 1 ELSE 0 END), "
                           "sum(CASE WHEN parent_id IS NOT NULL THEN 1 ELSE 0 END) FROM dept"),
            {}, token);
        QCOMPARE(stats.rows.first().at(0).toInt(), 20);
        QVERIFY(stats.rows.first().at(1).toInt() >= 1);
        QVERIFY(stats.rows.first().at(2).toInt() >= 1);
        const auto fkCheck = db->execute(QStringLiteral("PRAGMA foreign_key_check"), {}, token);
        QVERIFY(fkCheck.rows.isEmpty());
    }

    void validationAndTypeDescriptionHelpers() {
        TableDefinition tbl;
        TableColumn amt;
        amt.name = QStringLiteral("total_amount");
        amt.type = QStringLiteral("positive_amount");
        amt.nullable = false;
        amt.resolvedBaseType = QStringLiteral("numeric(12,2)");
        amt.domainCheckExpression = QStringLiteral("(VALUE > (0)::numeric)");
        tbl.columns.append(amt);

        // NOT NULL without default left on "default" must fail validation immediately
        const QString err = validateGenerationFieldRule(
            tbl, amt, DatabaseKind::PostgreSQL,
            QJsonObject{{QStringLiteral("kind"), QStringLiteral("default")}});
        QVERIFY(!err.isEmpty());
        QVERIFY(err.contains(QStringLiteral("total_amount")));

        // Positive range passes validation
        const QString ok = validateGenerationFieldRule(
            tbl, amt, DatabaseKind::PostgreSQL,
            QJsonObject{{QStringLiteral("kind"), QStringLiteral("number")},
                        {QStringLiteral("value"), QStringLiteral("1.00..50.00")}});
        QVERIFY2(ok.isEmpty(), qPrintable(ok));

        const QString tip = describeColumnTypeForGeneration(tbl, amt, DatabaseKind::PostgreSQL);
        QVERIFY(tip.contains(QStringLiteral("positive_amount")));
        QVERIFY(tip.contains(QStringLiteral("numeric(12,2)")));
        QVERIFY(tip.contains(QStringLiteral("VALUE > (0)::numeric")));
    }

    void extractErrorObjectReferenceParsesPlPgSqlContext() {
        using namespace quesail;
        const auto ogRef = extractErrorObjectReference(
            QStringLiteral("表 customers 生成失败：[*.*.0.1:56936/*.*.0.1:25432] ERROR: function to_jsonb(customers) does not exist\n"
                           "  建议：No function matches the given name and argument types.\n"
                           "  在位置：PL/pgSQL function audit_customers_trigger() line 4 at SQL statement"));
        QVERIFY(ogRef.valid());
        QVERIFY(ogRef.schema.isEmpty());
        QCOMPARE(ogRef.object, QStringLiteral("audit_customers_trigger"));
        QCOMPARE(ogRef.kindHint, QStringLiteral("function"));

        const auto qualifiedFn = extractErrorObjectReference(
            QStringLiteral("CONTEXT: PL/pgSQL function public.audit_customers_trigger(integer) line 12 at RETURN"));
        QVERIFY(qualifiedFn.valid());
        QCOMPARE(qualifiedFn.schema, QStringLiteral("public"));
        QCOMPARE(qualifiedFn.object, QStringLiteral("audit_customers_trigger"));
        QCOMPARE(qualifiedFn.kindHint, QStringLiteral("function"));

        const auto quotedFn = extractErrorObjectReference(
            QStringLiteral("CONTEXT: PL/pgSQL function \"App\".\"audit_fn\"(text) line 5"));
        QVERIFY(quotedFn.valid());
        QCOMPARE(quotedFn.schema, QStringLiteral("App"));
        QCOMPARE(quotedFn.object, QStringLiteral("audit_fn"));
        QCOMPARE(quotedFn.kindHint, QStringLiteral("function"));

        const auto procRef = extractErrorObjectReference(
            QStringLiteral("CONTEXT: PL/pgSQL procedure public.sync_orders() line 8"));
        QVERIFY(procRef.valid());
        QCOMPARE(procRef.schema, QStringLiteral("public"));
        QCOMPARE(procRef.object, QStringLiteral("sync_orders"));
        QCOMPARE(procRef.kindHint, QStringLiteral("procedure"));

        const auto plainErr = extractErrorObjectReference(
            QStringLiteral("ERROR: function to_jsonb(customers) does not exist"));
        QVERIFY(!plainErr.valid());
    }

    void resolvePostgresRoutineOidCases() {
        struct MockPgDatabase final : public quesail::Database {
            std::function<QueryResult(const QString&)> handler;
            QStringList queries;
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                queries.append(sql);
                return handler ? handler(sql) : QueryResult{};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("openGauss 5.0"); }
        };

        auto makeRow = [](const QString& oid, int nargs, int isTrigger, const QString& schema) {
            return QVector<QVariant>{oid, nargs, isTrigger, schema};
        };

        // 1. Empty node.key on OpenGauss: uses propackageid=0, LEFT JOIN pg_type, no ::regtype.
        {
            MockPgDatabase db;
            db.handler = [&](const QString&) {
                QueryResult r;
                r.rows.append(makeRow(QStringLiteral("16455"), 0, 1, QStringLiteral("public")));
                return r;
            };
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("audit_customers_trigger");
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QCOMPARE(node.key, QStringLiteral("16455"));
            QCOMPARE(db.queries.size(), 1);
            const QString sql = db.queries.first();
            QVERIFY(sql.contains(QStringLiteral("p.propackageid = 0")));
            QVERIFY(sql.contains(QStringLiteral("LEFT JOIN pg_catalog.pg_type")));
            QVERIFY(sql.contains(QStringLiteral("t.typname = 'trigger'")));
            QVERIFY(!sql.contains(QStringLiteral("::regtype")));
        }

        // 2. 64-char SHA-256 hex fingerprint + empty schema -> current_schema() and fills node.schema.
        {
            MockPgDatabase db;
            db.handler = [&](const QString&) {
                QueryResult r;
                r.rows.append(makeRow(QStringLiteral("24680"), 0, 1, QStringLiteral("public")));
                return r;
            };
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.object = QStringLiteral("audit_customers_trigger");
            node.key = QString(64, QLatin1Char('a'));
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QCOMPARE(node.key, QStringLiteral("24680"));
            QCOMPARE(node.schema, QStringLiteral("public"));
            QVERIFY(db.queries.first().contains(QStringLiteral("n.nspname = current_schema()")));
        }

        // 3. Intentionally malformed non-empty key must NOT be auto-resolved.
        {
            MockPgDatabase db;
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("audit_customers_trigger");
            node.key = QStringLiteral("abc");
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QVERIFY(db.queries.isEmpty());
            QCOMPARE(node.key, QStringLiteral("abc"));
        }

        // 4a. Overload disambiguation: unique trigger function wins.
        {
            MockPgDatabase db;
            db.handler = [&](const QString&) {
                QueryResult r;
                r.rows.append(makeRow(QStringLiteral("101"), 0, 1, QStringLiteral("public")));
                r.rows.append(makeRow(QStringLiteral("102"), 1, 0, QStringLiteral("public")));
                return r;
            };
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("audit_fn");
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QCOMPARE(node.key, QStringLiteral("101"));
        }

        // 4b. Overload disambiguation: unique 0-arg function wins.
        {
            MockPgDatabase db;
            db.handler = [&](const QString&) {
                QueryResult r;
                r.rows.append(makeRow(QStringLiteral("201"), 0, 0, QStringLiteral("public")));
                r.rows.append(makeRow(QStringLiteral("202"), 2, 0, QStringLiteral("public")));
                return r;
            };
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("helper_fn");
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QCOMPARE(node.key, QStringLiteral("201"));
        }

        // 4c. Ambiguous multi-arg non-trigger overloads must stay empty.
        {
            MockPgDatabase db;
            db.handler = [&](const QString&) {
                QueryResult r;
                r.rows.append(makeRow(QStringLiteral("301"), 1, 0, QStringLiteral("public")));
                r.rows.append(makeRow(QStringLiteral("302"), 2, 0, QStringLiteral("public")));
                return r;
            };
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("calc_fn");
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QVERIFY(node.key.isEmpty());
        }

        // 5. Legacy fallback when p.prokind fails.
        {
            MockPgDatabase db;
            db.handler = [&](const QString& sql) {
                QueryResult r;
                if (sql.contains(QStringLiteral("p.prokind"))) {
                    r.error = QStringLiteral("ERROR: column p.prokind does not exist");
                    return r;
                }
                r.rows.append(makeRow(QStringLiteral("401"), 0, 1, QStringLiteral("public")));
                return r;
            };
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("legacy_trigger");
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QCOMPARE(node.key, QStringLiteral("401"));
            QCOMPARE(db.queries.size(), 2);
        }

        // 6. Kingbase renamed catalog (sys_catalog.sys_*).
        {
            MockPgDatabase db;
            db.handler = [&](const QString&) {
                QueryResult r;
                r.rows.append(makeRow(QStringLiteral("501"), 0, 1, QStringLiteral("public")));
                return r;
            };
            ConnectionProfile p;
            p.driver = DatabaseKind::Kingbase;
            CatalogNode node;
            node.kind = QStringLiteral("function");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("kb_trigger");
            resolvePostgresRoutineOidIfNeeded(db, p, node, cancellation());
            QCOMPARE(node.key, QStringLiteral("501"));
            const QString sql = db.queries.first();
            QVERIFY(sql.contains(QStringLiteral("sys_catalog.sys_proc")));
            QVERIFY(sql.contains(QStringLiteral("sys_catalog.sys_namespace")));
            QVERIFY(sql.contains(QStringLiteral("sys_catalog.sys_type")));
        }
    }

    void selectFromSequenceInPostgresOpenGaussAndMariaDb() {
        struct MockSeqDb final : Database {
            std::function<QueryResult(const QString&)> handler;
            QStringList queries;
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                queries.append(sql);
                return handler ? handler(sql) : QueryResult{};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("openGauss 5.0.0"); }
        };

        // 1. End-to-end openGauss JDBC sequence metadata + compiler check
        {
            MockSeqDb db;
            db.handler = [](const QString& sql) {
                Q_UNUSED(sql);
                QueryResult r;
                r.rows.append(QVector<QVariant>{
                    QStringLiteral("public"),
                    QStringLiteral("audit_log_log_id_seq"),
                    QStringLiteral("audit seq"),
                    QStringLiteral("16401")
                });
                return r;
            };
            MetadataSnapshot snap;
            snap.driver = DatabaseKind::OpenGauss;
            snap.database = QStringLiteral("test");
            snap.schema = QStringLiteral("public");
            snap.searchPath = QStringList{QStringLiteral("public")};
            snap.tablesComplete = true;
            snap.columnsComplete = true;
            snap.verified = true;
            snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            jdbc_gauss_detail::supplementScopedPostgresMetadataSequences(
                db, DatabaseKind::OpenGauss,
                QStringLiteral("pg_catalog.pg_class"),
                QStringLiteral("pg_catalog.pg_namespace"),
                QStringLiteral("pg_catalog.obj_description"),
                QStringLiteral("pg_catalog"),
                snap, cancellation());
            QVERIFY(db.queries.size() == 1);
            QVERIFY(db.queries.first().contains(QStringLiteral("c.relkind IN ('S','L')")));
            QCOMPARE(snap.objects.size(), 1);
            QCOMPARE(snap.objects.first().kind, QStringLiteral("sequence"));
            QCOMPARE(snap.objects.first().name, QStringLiteral("audit_log_log_id_seq"));

            auto snapPtr = std::make_shared<MetadataSnapshot>(std::move(snap));
            MetadataCatalog catalog(snapPtr);
            sql::compiler::LanguageOptions opts;
            opts.extension = sql::compiler::SqlExtension::OpenGauss;
            sql::compiler::NameResolutionContext ctx;
            ctx.database = "test";
            ctx.schema = "public";
            ctx.postgresSearchPath = std::make_shared<std::vector<sql::compiler::PgSearchPathEntry>>(
                std::vector<sql::compiler::PgSearchPathEntry>{{"public", false}});

            const auto q1 = sql::compiler::compile(
                sql::compiler::Dialect::PostgreSQL,
                R"(SELECT last_value, is_called FROM "public"."audit_log_log_id_seq";)",
                opts, &catalog, ctx);
            QVERIFY2(q1->diagnostics.empty(),
                     q1->diagnostics.empty() ? "" : q1->diagnostics.front().message.c_str());

            const auto q2 = sql::compiler::compile(
                sql::compiler::Dialect::PostgreSQL,
                "SELECT last_value, is_called, log_cnt, uuid FROM audit_log_log_id_seq;",
                opts, &catalog, ctx);
            QVERIFY2(q2->diagnostics.empty(),
                     q2->diagnostics.empty() ? "" : q2->diagnostics.front().message.c_str());

            const auto qMissing = sql::compiler::compile(
                sql::compiler::Dialect::PostgreSQL,
                R"(SELECT last_value FROM "public"."missing_seq";)",
                opts, &catalog, ctx);
            QVERIFY(!qMissing->diagnostics.empty());
            QCOMPARE(qMissing->diagnostics.front().code, sql::compiler::DiagnosticCode::UnknownTable);

            const auto qDelete = sql::compiler::compile(
                sql::compiler::Dialect::PostgreSQL,
                R"(DELETE FROM "public"."audit_log_log_id_seq";)",
                opts, &catalog, ctx);
            QVERIFY(!qDelete->diagnostics.empty());
            QCOMPARE(qDelete->diagnostics.front().code, sql::compiler::DiagnosticCode::UnknownTable);
        }

        // 2. MariaDB sequence SELECT check
        {
            sql::compiler::MemoryCatalog catalog;
            sql::compiler::CatalogObjectDefinition seq;
            seq.kind = sql::compiler::CatalogObjectKind::Sequence;
            seq.database = "app";
            seq.schema = "app";
            seq.name = "seq_order";
            catalog.objects.push_back(std::move(seq));
            sql::compiler::NameResolutionContext ctx;
            ctx.database = "app";
            ctx.schema = "app";
            const auto res = sql::compiler::compile(
                sql::compiler::Dialect::MariaDB,
                "SELECT next_not_cached_value, `increment`, cache_size FROM seq_order;",
                {}, &catalog, ctx);
            QVERIFY2(res->diagnostics.empty(),
                     res->diagnostics.empty() ? "" : res->diagnostics.front().message.c_str());
        }
    }
};

QTEST_MAIN(DataGenerationTypesTest)
#include "data_generation_types_test.moc"

#include "quesail/query_snippets.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/query_safety.hpp"
#include <QtTest>
#include <QTemporaryDir>
using namespace quesail;
class QuerySnippetTests : public QObject {
    Q_OBJECT
    static QuerySnippet snippet(QString id,QString name,QString sql,QString group = {}) {
        return {id,"profile","demo",group,name,"description",sql,false};
    }
private slots:
    void groupsAndPersistence() {
        QTemporaryDir directory;
        const auto path = localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &library) {
            library.groups = {{"g1","profile","demo",{},"一级"},{"g2","profile","demo","g1","二级"},{"g3","profile","demo","g2","三级"}};
            library.snippets << snippet("s1","常用过滤","WHERE active = 1","g3");
        });
        auto library = loadQuerySnippets(path);
        QCOMPARE(library.groupDepth("g3"),3);
        QCOMPARE(library.groupPath("g3"),QString("一级 / 二级 / 三级"));
        QCOMPARE(library.find("s1")->description,QString("description"));
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.groups << QuerySnippetGroup{"g4","profile","demo","g3","四级"};}),std::runtime_error);
        QCOMPARE(loadQuerySnippets(path).groups.size(),3);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.groups[0].parentId="g3";}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.groups[2].profileId="other";}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets[0].groupId="missing";}),std::runtime_error);
    }
    void archivedNamesRemainReservedAndReferencesLive() {
        QTemporaryDir directory; const auto path=localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &l){l.snippets << snippet("s","Filter","WHERE active=1");});
        updateQuerySnippets(path,[](auto &l){l.snippets[0].archived=true;});
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets << snippet("copy","filter","SELECT 1");}),std::runtime_error);
        auto l=loadQuerySnippets(path);
        QVERIFY(l.find("s")->archived);
        QVERIFY(expandQuerySnippets(l,"profile","demo","SELECT * FROM t {{snippet: Filter}}").contains("WHERE active=1"));
        updateQuerySnippets(path,[](auto &l){l.snippets[0].sql="WHERE active=2";});
        QVERIFY(expandQuerySnippets(loadQuerySnippets(path),"profile","demo","{{snippet: Filter}}").contains("active=2"));
        updateQuerySnippets(path,[](auto &l){l.snippets[0].archived=false;});
        QVERIFY(!loadQuerySnippets(path).find("s")->archived);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets.clear();}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets[0].name="renamed";}),std::runtime_error);
        QVERIFY(loadQuerySnippets(path).find("s"));
    }
    void unicodeNamesAreUniqueAcrossDatabasesAndCorruptStorageIsNotOverwritten() {
        QTemporaryDir directory;const auto path=localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &l){l.snippets << snippet("a",QString::fromUtf8("café"),"SELECT 1");});
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){
            auto copy=snippet("b",QString::fromUtf8("cafe\xCC\x81"),"SELECT 2");copy.database="other";l.snippets << copy;
        }),std::runtime_error);
        const QByteArray invalid="{broken";LocalStore(path).putDocument("query-snippets",invalid);
        QVERIFY_EXCEPTION_THROWN(loadQuerySnippets(path),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets.clear();}),std::runtime_error);
        QCOMPARE(*LocalStore(path).document("query-snippets"),invalid);
    }
    void nestedReferencesAndCycles() {
        QTemporaryDir directory;const auto path=localStorePath(directory.path());
        updateQuerySnippets(path,[](auto &l){
            l.snippets << snippet("a","base","active={{active}}");
            l.snippets << snippet("b","filter","WHERE {{snippet: base}}");
        });
        const auto sql=expandQuerySnippets(loadQuerySnippets(path),"profile","demo","SELECT * FROM t {{snippet: filter}}");
        QVERIFY(sql.contains("active={{active}}"));
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets[0].sql="{{snippet: filter}}";}),std::runtime_error);
        QCOMPARE(loadQuerySnippets(path).find("a")->sql,QString("active={{active}}"));
        QVERIFY_EXCEPTION_THROWN(updateQuerySnippets(path,[](auto &l){l.snippets << snippet("self","self","{{snippet: self}}");}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(loadQuerySnippets(path),"other","demo","{{snippet: base}}"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(loadQuerySnippets(path),"profile","other","{{snippet: base}}"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(loadQuerySnippets(path),"profile","demo","{{snippet: missing}}"),std::runtime_error);
    }
    void stringsCommentsAndIdentifiersAreUntouched() {
        QuerySnippetLibrary l;l.snippets << snippet("a","filter","x=1 -- trailing comment");
        const QString literal=R"(SELECT '{{snippet: missing}}', "{{snippet: missing}}", `{{snippet: missing}}` /* {{snippet: missing}} */ -- {{snippet: missing}}
# {{snippet: missing}}
)";
        QCOMPARE(expandQuerySnippets(l,"profile","demo",literal),literal);
        const auto sql=expandQuerySnippets(l,"profile","demo","WHERE {{snippet: filter}} AND y=2");
        QVERIFY(sql.contains("comment\n AND y=2"));
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{snippet: filter}"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{bogus: filter}}"),std::runtime_error);
    }
    void queryLibraryReferencesShareCycleAndSizeGuards() {
        QuerySnippetLibrary l;l.snippets << snippet("a","filter","{{query: saved}}");
        auto resolver=[](const QString &name){return name=="saved"?QString("SELECT {{value}}"):QString{};};
        QVERIFY(expandQuerySnippets(l,"profile","demo","{{snippet: filter}}",resolver).contains("SELECT {{value}}"));
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{snippet: filter}}",[](const QString &){return QString("{{snippet: filter}}");}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo","{{query: saved}}"),std::runtime_error);
        l.snippets[0].sql=QString(256*1024,'a');
        QVERIFY_EXCEPTION_THROWN(expandQuerySnippets(l,"profile","demo",QString("{{snippet: filter}}").repeated(5)),std::runtime_error);
    }
    void completionKeepsParameterOffsets() {
        const std::string lead = "SELECT '{{ 用户 }}', `?1`, /* ?1 */ ";
        const std::string tail = " WHERE k=?12 AND v='?12' -- {{id}}";
        const std::string marker = "{{ 用户 }}";
        const auto source = lead + marker + tail;
        for (auto kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB}) {
            const auto result = completionParameterSql(kind, source, source.size());
            QVERIFY(result);
            QCOMPARE(result->size(), source.size());
            QCOMPARE(*result, lead + "?" + std::string(marker.size()-1, ' ') + " WHERE k=?   AND v='?12' -- {{id}}");
            QVERIFY(!completionParameterSql(kind, source, lead.size() + 3));
            for (const std::string sample : {"SELECT {{snippet: test}}", "SELECT {{1bad}}", "SELECT {{missing",
                                            "SELECT '{{x}}", "PREPARE p FROM 'SELECT ?1'",
                                            "CREATE PROCEDURE p() BEGIN SELECT ?1; END;"}) {
                const auto unchanged = completionParameterSql(kind, sample, 0);
                QVERIFY(unchanged && *unchanged == sample);
            }
        }
        const auto pg = completionParameterSql(DatabaseKind::PostgreSQL, source, 0);
        QVERIFY(pg && *pg == source);
        const auto tsql = completionParameterSql(DatabaseKind::SQLServer, "SELECT [?], '?', ? /* ? */", 0);
        QVERIFY(tsql && *tsql == "SELECT [?], '?', 0 /* ? */");
    }
    void templateParametersAreBoundAndDeduplicated() {
        const auto sql=QString("SELECT CAST({{ id }} AS SIGNED), {{id}}, '{{ignored}}', `{{ignored}}` /* {{ignored}} */; SELECT {{id}}, {{name}}");
        auto plan=inspectQueryParameters(DatabaseKind::MySQL,sql,{},{});
        QCOMPARE(plan.parameters.size(),2);
        QCOMPARE(plan.parameters[0].name,QString("{{id}}"));
        QCOMPARE(plan.parameters[0].locations.size(),3);
        QCOMPARE(plan.parameters[0].type,QueryParameterType::Integer);
        QCOMPARE(plan.statements[0].parameters,QVector<int>({0,0}));
        const auto native=nativeQueryParameterSql(DatabaseKind::MySQL,sql,plan);
        QVERIFY(native.contains("SELECT CAST(? AS SIGNED), ?"));
        QVERIFY(native.contains("'{{ignored}}'"));
        QVERIFY(!native.contains("{{id}}"));
        const auto bindings=bindQueryParameters(plan,{QVariant(42),QVariant("'; DROP TABLE users; --")});
        QCOMPARE(bindings.size(),2);
        QVERIFY(bindings[1].sql.contains("SELECT ?, ?"));
        QVERIFY(!bindings[1].sql.contains("DROP TABLE"));
        QCOMPARE(bindings[1].values[1].toString(),QString("'; DROP TABLE users; --"));
        QVERIFY_EXCEPTION_THROWN(inspectQueryParameters(DatabaseKind::MySQL,"SELECT {{bad-name}}",{},{}),std::runtime_error);
        const auto unicode=inspectQueryParameters(DatabaseKind::MySQL,"SELECT {{用户}}",{},{});
        QCOMPARE(unicode.parameters.size(),1);
    }
    void writesKeepQuotedTemplatesVerbatim() {
        using K = DatabaseKind;
        const auto sql = QStringLiteral(
            "INSERT INTO t(note) VALUES ('${value} {{key}} #{opt} :id ?');\n"
            "UPDATE t SET note='it''s ${value}, {{key}}, ${1}' WHERE id=23;");
        for (const auto driver : {K::MySQL, K::MariaDB, K::Oracle, K::SQLite, K::StarRocks,
                                  K::Doris, K::SelectDb, K::PostgreSQL, K::SQLServer}) {
            auto plan = inspectQueryParameters(driver, sql, {}, {});
            QVERIFY(plan.parameters.isEmpty());
            QCOMPARE(nativeQueryParameterSql(driver, sql, plan), sql);
        }
        QCOMPARE(expandQuerySnippets({}, "profile", "demo", sql), sql);
    }

    void analyticalArrayValueBindings() {
        using namespace quesail;
        using K = DatabaseKind;
        const QString query = QStringLiteral(
            "SELECT array_max([1,${值}]), [${值},${x.y}], '${text}', `${field}` /* ${skip} */;\n"
            "UPDATE t SET v=? WHERE id=${x.y};");
        for (const auto kind : {K::StarRocks, K::Doris, K::SelectDb}) {
            QVERIFY(mayHaveQueryParameters(kind, "SELECT array_max([1,${a}])"));
            auto plan = inspectQueryParameters(kind, query, {}, {});
            QCOMPARE(plan.parameters.size(), 3);
            QCOMPARE(plan.parameters.front().name, QStringLiteral("${值}"));
            QCOMPARE(plan.parameters.front().locations.size(), 2);
            const auto native = nativeQueryParameterSql(kind, query, plan);
            QCOMPARE(native, QString("SELECT array_max([1,?]), [?,?], '${text}', `${field}` /* ${skip} */;\n"
                                     "UPDATE t SET v=? WHERE id=?;"));
            const auto bound = bindQueryParameters(plan, {3, 17, 42});
            QCOMPARE(bound.size(), 2);
            QCOMPARE(bound.first().values, QVector<QVariant>({3, 3, 17}));
            QCOMPARE(bound.last().values, QVector<QVariant>({42, 17}));
            const auto bytes = query.toStdString();
            const auto masked = completionParameterSql(kind, bytes, bytes.size());
            QVERIFY(masked && masked->size() == bytes.size());
            QCOMPARE(masked->find("UPDATE"), bytes.find("UPDATE"));
            QCOMPARE(masked->at(bytes.find('$')), '?');
            QVERIFY(!completionParameterSql(kind, bytes, bytes.find('$') + 2));
            for (const auto *sample : {"SELECT '${foo}'", "SELECT `${col}`", "SELECT 1 -- ${x}",
                                       "SELECT ${a + b}", "SELECT ${unfinished", "PREPARE x FROM '${x}'"})
                QVERIFY(inspectQueryParameters(kind, sample, {}, {}).parameters.isEmpty());
        }
        for (const auto kind : {K::MySQL, K::PostgreSQL, K::SQLServer})
            QVERIFY(inspectQueryParameters(kind, "SELECT ${a}", {}, {}).parameters.isEmpty());
    }

    void postgresParameterBoundaries() {
        constexpr auto pg = DatabaseKind::PostgreSQL;
        for (const auto *sql : {"SELECT $1abc", "SELECT $2_3", "SELECT 1; SELECT $4名称"})
            QVERIFY_EXCEPTION_THROWN(inspectQueryParameters(pg, sql, {}, {}), std::runtime_error);
        const auto safe = inspectQueryParameters(pg,
            R"(SELECT $7::int, $7 name, $7/* comment */label, field$3, "$2x", '$1x', $$ $4x $$)", {}, {});
        QCOMPARE(safe.parameters.size(), 1);
        QCOMPARE(safe.parameters[0].locations.size(), 3);
        QCOMPARE(safe.statements[0].sql,
            QString(R"(SELECT $1::int, $1 name, $1/* comment */label, field$3, "$2x", '$1x', $$ $4x $$)"));
        sql::compiler::ServerVersionOptions legacy;
        legacy.postgresMajor = 14;
        const auto old = inspectQueryParameters(pg, "SELECT $1label", {}, {}, {}, {}, legacy);
        QCOMPARE(old.parameters.size(), 1);
        QCOMPARE(old.statements[0].sql, QString("SELECT $1label"));
    }
    void postgresArrayParameters() {
        const auto plan = inspectQueryParameters(DatabaseKind::PostgreSQL,
            "SELECT $1::character varying(32)[], $2::int ARRAY, $3::timestamp(3) with time zone ARRAY[2], "
            "CAST($4 AS numeric(12,2)[3]), $5::character varying(32), $6::integer, "
            "$7::double precision, $8::timestamp(3) with time zone", {}, {});
        QCOMPARE(plan.parameters.size(), 8);
        for (int i = 0; i < 4; ++i)
            QCOMPARE(plan.parameters[i].type, QueryParameterType::Unknown);
        QCOMPARE(plan.parameters[4].type, QueryParameterType::Text);
        QCOMPARE(plan.parameters[5].type, QueryParameterType::Integer);
        QCOMPARE(plan.parameters[6].type, QueryParameterType::Real);
        QCOMPARE(plan.parameters[7].type, QueryParameterType::Timestamp);
        // Explicit cast hints also work when another clause cannot be parsed.
        const auto fallback = inspectQueryParameters(DatabaseKind::PostgreSQL,
            "SELECT $1::character varying(20) /* array */ [], $2::integer ARRAY, $3::integer FROM", {}, {});
        QCOMPARE(fallback.parameters.size(), 3);
        QCOMPARE(fallback.parameters[0].type, QueryParameterType::Unknown);
        QCOMPARE(fallback.parameters[1].type, QueryParameterType::Unknown);
        QCOMPARE(fallback.parameters[2].type, QueryParameterType::Integer);
    }
    void dottedTemplateParameters() {
        const auto query = QStringLiteral(
            "SELECT CAST({{ 客户.订单2.编号 }} AS SIGNED), {{客户.订单2.编号}}, '{{ignored.id}}', "
            "`{{quoted.id}}` /* {{comment.id}} */;\nSELECT {{user.id}}, {{客户.订单2.编号}}");
        for (const auto kind : {DatabaseKind::MySQL, DatabaseKind::TiDB, DatabaseKind::MariaDB, DatabaseKind::OceanBase}) {
            auto plan = inspectQueryParameters(kind, query, {}, {});
            QCOMPARE(plan.parameters.size(), 2);
            QCOMPARE(plan.parameters[0].name, QStringLiteral("{{客户.订单2.编号}}"));
            QCOMPARE(plan.parameters[0].locations.size(), 3);
            QCOMPARE(plan.parameters[0].locations.last().line, 2);
            QCOMPARE(plan.parameters[1].name, QString("{{user.id}}"));
            QCOMPARE(plan.statements.size(), 2);
            QCOMPARE(plan.statements[0].parameters, QVector<int>({0, 0}));
            QCOMPARE(plan.statements[1].parameters, QVector<int>({1, 0}));
            const auto native = nativeQueryParameterSql(kind, query, plan);
            QVERIFY(native.contains("SELECT CAST(? AS SIGNED), ?, '{{ignored.id}}', `{{quoted.id}}` /* {{comment.id}} */"));
            QVERIFY(native.endsWith("SELECT ?, ?"));
            const auto input = QStringLiteral("'text' /* 备注 */");
            const auto bound = bindQueryParameters(plan, {QVariant(42), input});
            QCOMPARE(bound.size(), 2);
            QVERIFY(!bound[1].sql.contains(input));
            QCOMPARE(bound[1].values, QVector<QVariant>({input, QVariant(42)}));
            const std::string sql = "SELECT {{客户.订单2.编号}} FROM users";
            const auto masked = completionParameterSql(kind, sql, sql.size());
            QVERIFY(masked && masked->size() == sql.size());
            QCOMPARE(masked->at(7), '?');
            QCOMPARE(masked->find("FROM"), sql.find("FROM"));
            QVERIFY(!completionParameterSql(kind, sql, sql.find("订单")));
        }
        for (const auto *path : {".name", "name.", "a..b", "a.0bad", "a. b", "a.b-c", "a.b()"}) {
            const auto sql = QStringLiteral("SELECT {{") + path + "}}";
            const auto unchanged = completionParameterSql(DatabaseKind::MySQL, sql.toStdString(), 0);
            QVERIFY(unchanged && *unchanged == sql.toStdString());
            QVERIFY_EXCEPTION_THROWN(inspectQueryParameters(DatabaseKind::MySQL, sql, {}, {}), std::runtime_error);
        }
        const auto sql = QStringLiteral("UPDATE users SET name={{input.name}} WHERE id={{filter.id}};");
        auto plan = inspectQueryParameters(DatabaseKind::MySQL, sql, {}, {});
        const auto native = nativeQueryParameterSql(DatabaseKind::MySQL, sql, plan);
        QCOMPARE(native, QString("UPDATE users SET name=? WHERE id=?;"));
        const auto bound = bindQueryParameters(plan, {QStringLiteral("Li"), qlonglong(7)});
        QByteArray predicate = "id=?";
        QVector<QVariant> values;
        QVERIFY(rewriteQueryPredicate(DatabaseKind::MySQL, predicate, native.toUtf8().indexOf("id=?"),
                                      &bound.front(), values));
        QCOMPARE(values.size(), 1);
        QCOMPARE(values.front().toLongLong(), qlonglong(7));
    }
    void templateWritePredicatesKeepSafetyBindingRanges() {
        const QString source="UPDATE users SET active={{active}} WHERE id={{用户}};";
        auto plan=inspectQueryParameters(DatabaseKind::MySQL,source,{},{});
        const auto native=nativeQueryParameterSql(DatabaseKind::MySQL,source,plan);
        QCOMPARE(native,QString("UPDATE users SET active=? WHERE id=?;"));
        const auto bound=bindQueryParameters(plan,{true,qlonglong(7)});
        QByteArray predicate="id=?";QVector<QVariant> values;
        QVERIFY(rewriteQueryPredicate(DatabaseKind::MySQL,predicate,native.toUtf8().indexOf("id=?"),&bound.front(),values));
        QCOMPARE(values.size(),1);QCOMPARE(values.front().toLongLong(),qlonglong(7));
        QuerySafetyPolicy policy;
        const auto findings=inspectQuerySafety(DatabaseKind::MySQL,native,policy,cancellation());
        QCOMPARE(findings.size(),1);
        QVERIFY(findings.front().risk!=QueryRisk::Unverified);
    }
    void menusNeverExposeConnectionActionsOnSnippets() {
        using A=NodeAction;
        for(const auto &kind:{"querySnippets","snippetGroup","querySnippet"}) {
            const auto actions=nodeActions(kind,false,DatabaseKind::MySQL);
            QVERIFY(!actions.contains(A::NewConnection));QVERIFY(!actions.contains(A::DeleteConnection));
            QVERIFY(!actions.contains(A::NewDatabase));
            QCOMPARE(actions.contains(A::Refresh), QString(kind) != "querySnippet");
        }
        QVERIFY(nodeActions("querySnippet",false,DatabaseKind::MySQL).contains(A::OpenSnippet));
    }

    void queryLibraryIndexSurvivesDatabaseRenameAndRecoversOrphans() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString workspace = dir.path();
        const QString store = localStorePath(workspace);

        auto writeSql = [](const QString &absPath, const QString &sql) {
            QVERIFY(QDir().mkpath(QFileInfo(absPath).absolutePath()));
            QFile f(absPath);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
            f.write(sql.toUtf8());
        };

        // 1. Register a human-readable query under queries/files/.
        const QString relOrders = allocateQueryLibraryFilePath(workspace, QStringLiteral("orders.sql"));
        QCOMPARE(relOrders, QStringLiteral("files/orders.sql"));
        const QString absOrders = resolveQueryLibraryFilePath(workspace, relOrders);
        writeSql(absOrders, QStringLiteral("SELECT * FROM orders;"));
        const auto ordersEntry = registerQueryLibraryFile(
            workspace, store, QStringLiteral("orders"), relOrders,
            {QStringLiteral("p1"), QStringLiteral("shop"), QStringLiteral("public")}, {});
        QVERIFY(!ordersEntry.id.isEmpty());

        // 2. Legacy hashed directory file for (p1, old_db, old_schema).
        const QString legacyDir = queryLibraryDirectory(workspace, QStringLiteral("p1"),
                                                        QStringLiteral("old_db"), QStringLiteral("old_schema"));
        writeSql(QDir(legacyDir).filePath(QStringLiteral("legacy_report.sql")), QStringLiteral("SELECT 1;"));

        // 3. Unknown-hash orphan file (e.g. database/schema renamed or connection removed).
        const QString orphanAbs = QDir(workspace).filePath(QStringLiteral("queries/deadbeef1234/orphan.sql"));
        writeSql(orphanAbs, QStringLiteral("SELECT 2;"));

        // Sync resolves known legacy scope and surfaces orphan as unbound.
        const auto synced = syncQueryLibraryIndex(
            workspace, store,
            {{QStringLiteral("p1"), QStringLiteral("shop"), QStringLiteral("public")},
             {QStringLiteral("p1"), QStringLiteral("old_db"), QStringLiteral("old_schema")}});
        QCOMPARE(int(synced.entries.size()), 3);

        const auto *legacyEntry = synced.findByScopeAndName(
            QStringLiteral("p1"), QStringLiteral("old_db"), QStringLiteral("old_schema"),
            QStringLiteral("legacy_report"));
        QVERIFY(legacyEntry != nullptr);
        const auto *orphanEntry = synced.findByRelativePath(QStringLiteral("deadbeef1234/orphan.sql"));
        QVERIFY(orphanEntry != nullptr);
        QVERIFY(orphanEntry->profileId.isEmpty());

        // Rebind legacy_report from old_db -> new_db without moving the file on disk.
        const QString legacyId = legacyEntry->id;
        updateQueryLibraryIndex(store, [&](QueryLibraryIndex &idx) {
            for (auto &e : idx.entries) {
                if (e.id == legacyId) {
                    e.database = QStringLiteral("new_db");
                    e.schema = QStringLiteral("new_schema");
                }
            }
        });

        // After re-sync with old_db still known, user rebind MUST be preserved.
        const auto afterOld = listIndexedQueriesForScope(
            workspace, store, {QStringLiteral("p1"), QStringLiteral("old_db"), QStringLiteral("old_schema")});
        QVERIFY(afterOld.isEmpty());
        const auto afterNew = listIndexedQueriesForScope(
            workspace, store, {QStringLiteral("p1"), QStringLiteral("new_db"), QStringLiteral("new_schema")});
        QCOMPARE(int(afterNew.size()), 1);
        QCOMPARE(afterNew.at(0).name, QStringLiteral("legacy_report"));
        QCOMPARE(findSavedQueryFilePath(workspace, store, QStringLiteral("p1"),
                                        QStringLiteral("new_db"), QStringLiteral("new_schema"),
                                        QStringLiteral("legacy_report")),
                 QDir::cleanPath(QDir(legacyDir).filePath(QStringLiteral("legacy_report.sql"))));
    }

    void legacyHashedDirectoryBackfillsScopeAfterEmptyScopeScan() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString workspace = dir.path();
        const QString store = localStorePath(workspace);

        const QString legacyDir = queryLibraryDirectory(
            workspace, QStringLiteral("p1"), QStringLiteral("legacy_db"), QStringLiteral("public"));
        QVERIFY(QDir().mkpath(legacyDir));
        const QString filePath = QDir(legacyDir).filePath(QStringLiteral("daily_metrics.sql"));
        QFile f(filePath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
        f.write("SELECT 42;");
        f.close();

        // First scan with empty known scopes registers the file without scope metadata.
        const auto firstScan = syncQueryLibraryIndex(workspace, store, {});
        QCOMPARE(int(firstScan.entries.size()), 1);
        QVERIFY(firstScan.entries.at(0).profileId.isEmpty());
        QVERIFY(firstScan.entries.at(0).database.isEmpty());
        QVERIFY(firstScan.entries.at(0).schema.isEmpty());

        // Subsequent scan with the matching scope MUST backfill profileId/database/schema.
        const auto secondScan = syncQueryLibraryIndex(
            workspace, store,
            {{QStringLiteral("p1"), QStringLiteral("legacy_db"), QStringLiteral("public")}});
        QCOMPARE(int(secondScan.entries.size()), 1);
        QCOMPARE(secondScan.entries.at(0).profileId, QStringLiteral("p1"));
        QCOMPARE(secondScan.entries.at(0).database, QStringLiteral("legacy_db"));
        QCOMPARE(secondScan.entries.at(0).schema, QStringLiteral("public"));
    }
};
QTEST_GUILESS_MAIN(QuerySnippetTests)
#include "query_snippets_test.moc"

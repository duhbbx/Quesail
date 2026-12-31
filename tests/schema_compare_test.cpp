#include "quesail/schema_compare.hpp"
#include "quesail/migration_ir.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/object_management.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <stdexcept>

namespace {

quesail::ConnectionProfile sqliteFixture(const QString &path) {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::SQLite;
    p.database = path;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(file.errorString().toStdString());
    return p;
}

void execSql(quesail::Database &db, const QString &sql) {
    const auto res = db.executeDefinition(sql, {}, quesail::cancellation());
    if (!res.error.isEmpty())
        throw std::runtime_error((res.error + QStringLiteral("\n") + sql).toStdString());
}

quesail::TableDefinition makeTable(const QString &name, const QList<QPair<QString, QString>> &cols) {
    quesail::TableDefinition tbl;
    tbl.node.kind = QStringLiteral("table");
    tbl.node.name = tbl.node.object = name;
    tbl.node.schema = QStringLiteral("main");
    tbl.exists = true;
    tbl.detailsLoaded = true;
    for (int i = 0; i < cols.size(); ++i) {
        quesail::TableColumn c;
        c.name = c.originalName = cols[i].first;
        c.type = cols[i].second;
        if (i == 0) {
            c.primaryKey = 1;
            c.nullable = false;
        }
        tbl.columns.push_back(c);
    }
    return tbl;
}

int findStatementIndex(const QStringList &statements, const QString &needle) {
    for (int i = 0; i < statements.size(); ++i) {
        if (statements[i].contains(needle, Qt::CaseInsensitive))
            return i;
    }
    return -1;
}

class DefaultMetadata final : public quesail::Database {
public:
    bool maria = false;
    quesail::QueryResult execute(const QString &sql, quesail::QueryLimits, const quesail::Cancellation &) override {
        quesail::QueryResult r;
        if (sql.startsWith("SELECT t.table_name,t.table_type="))
            r.rows={{"products",false,"","", "InnoDB", "utf8mb4_general_ci", "Dynamic"}};
        if (sql.startsWith("SELECT c.table_name,c.column_name,")) {
            r.rows={{"products","id","int",false,QVariant(),1,"auto_increment","",0,""},
                    {"products","code","varchar(36)",true,"uuid()",0,"DEFAULT_GENERATED","",0,""},
                    {"products","label","varchar(90)",true,"CURRENT_TIMESTAMP",0,"","",0,""},
                    {"products","state","enum('active','inactive')",false,"active",0,"","",0,""},
                    {"products","time_stamp","timestamp(6)",true,"CURRENT_TIMESTAMP(6)",0,"DEFAULT_GENERATED","",0,""}};
            if (maria) {
                r.rows[1][6] = "";
                r.rows[2][4] = "concat('x','1')";
                r.rows[3][4] = "'active'";
            } else {
                r.rows.append({"products","note","varchar(50)",true,"it's  ok",0,"","",0,""});
                r.rows.append({"products","blank","varchar(50)",true,QStringLiteral(""),0,"","",0,""});
            }
        }
        return r;
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return maria ? "10.5.16" : "8.0.36"; }
};

class PgCatalogFixture final : public quesail::Database {
public:
    QString version;
    QString indexDdl;
    QString partitionKey;
    bool emitPartitionSpec = false;
    QStringList requests;
    quesail::QueryResult execute(const QString &sql, quesail::QueryLimits, const quesail::Cancellation &) override {
        requests.append(sql);
        quesail::QueryResult r;
        if (sql == QLatin1String("SELECT current_schema()")) {
            r.rows = {{"public"}};
            return r;
        }
        if (emitPartitionSpec && !partitionKey.isEmpty() && sql.startsWith("SELECT c.oid::text, c.relkind::text")) {
            r.rows = {{"42", "p", partitionKey}};
            return r;
        }
        if (emitPartitionSpec && sql.startsWith("SELECT chn.nspname, ch.relname, pg_catalog.pg_get_expr(ch.relpartbound, ch.oid), (ch.relkind = 'p')::int")) {
            r.rows = {{"archive", "orders.1", "FOR VALUES FROM (1) TO (20)", 1, "fast", 12, 0, 0, ""},
                      {"public", "other", "DEFAULT", 0, "", -1, 0, 0, ""}};
            return r;
        }
        if (sql.startsWith("SELECT c.oid,COALESCE(d.description")) {
            r.rows = {{"42", "", "fast"}};
            if (sql.contains("pg_catalog.pg_get_partkeydef(c.oid)"))
                r.rows[0] << QVariant(partitionKey.isEmpty() ? "r" : "p") << QVariant(partitionKey);
        }
        if (sql.contains("inh.inhparent=42") && sql.contains("ch.relpartbound"))
            r.rows = {{"archive", "orders.1", "FOR VALUES FROM (1) TO (20)", "HASH (id)", "fast", 12},
                      {"public", "other", "DEFAULT", QVariant(), "", -1}};
        if(sql.startsWith("SELECT t.relname,t.relkind="))r.rows={{"orders",false,"",""}};
        if(sql.startsWith("SELECT t.relname,a.attname,"))r.rows={{"orders","id","int",false,QVariant(),1,"","",0,"","","pk"}};
        if (!indexDdl.isEmpty() && sql.startsWith("SELECT t.relname,a.attname,"))
            r.rows.append({"orders","note","text",true,QVariant(),0,"","",0,"","",""});
        if (!indexDdl.isEmpty() && sql.startsWith("SELECT t.relname,COALESCE(c.conname,"))
            r.rows = {{"orders","ix",true,false,"",0,true,indexDdl,0,"btree"},
                      {"orders","ix",true,false,"id",0,true,"",0,"btree"}};
        if (!indexDdl.isEmpty() && sql.contains("indexdef(i.indexrelid)"))
            r.rows = {{"ix",indexDdl,false,"",true,"55","","fast","i"}};
        if(sql.startsWith("SELECT a.attname,format_type")) {
            r.rows={{"id","int",1,QVariant(),1,"",""}};
            if (emitPartitionSpec) r.rows.append({"note","text",0,QVariant(),0,"",""});
        }
        return r;
    }
    QStringList tables() override{return {};}
    QString serverVersion() override{return version;}
};

} // namespace

class SchemaCompareTest : public QObject {
    Q_OBJECT

private slots:
    void oceanBaseOracleFunctionIndexKeepsExpressionAndSort() {
        using namespace quesail;
        class Catalog final : public Database {
        public:
            bool missing = false;
            QString indexSql;
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                QueryResult result;
                if (sql.startsWith("SELECT t.object_name,")) {
                    if (!sql.contains("t.object_name>")) result.rows = {{"MEMBER", false, "", ""}};
                    return result;
                }
                if (sql.startsWith("SELECT a.table_name,a.column_name,")) {
                    result.rows = {{"MEMBER","EMAIL","VARCHAR2(80)",true,QVariant(),0,"","",0,"","",""},
                                   {"MEMBER","ORG","INTEGER",true,QVariant(),0,"","",0,"","",""}};
                    return result;
                }
                if (!sql.contains("FROM all_indexes", Qt::CaseInsensitive)) return result;
                indexSql = sql;
                if (sql.startsWith("SELECT i.table_name,")) {
                    result.rows = {{"MEMBER", "IX_FIND", 1, 0, "SYS_NC0004$", 1, 0, "", 0, "",
                                    missing ? "" : "LOWER(\"EMAIL\")"},
                                   {"MEMBER", "IX_FIND", 1, 0, "ORG", 0, 0, "", 0, "", ""}};
                    return result;
                }
                result.rows = {
                    {"OPS", "IX_FIND", "UNIQUE", "FUNCTION-BASED NORMAL", "SYS_NC0004$", "ASC",
                     "NO", "VISIBLE", "VALID", "", missing ? "" : "LOWER(\"EMAIL\")"},
                    {"OPS", "IX_FIND", "UNIQUE", "FUNCTION-BASED NORMAL", "ORG", "DESC",
                     "NO", "VISIBLE", "VALID", "", QVariant{}},
                    {"OPS", "IX_ORG", "NONUNIQUE", "NORMAL", "ORG", "ASC",
                     "NO", "VISIBLE", "VALID", "", QVariant{}}};
                return result;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "4.2.5"; }
        } db;
        ConnectionProfile p;
        p.driver = DatabaseKind::OceanBaseOracle;
        const auto base = makeTable("MEMBER", {{"EMAIL", "VARCHAR2(80)"}, {"ORG", "INTEGER"}});
        auto table = base;
        table.node.schema = "OPS";
        auto before = table;
        readTableDetails(db, p, table, cancellation());
        QCOMPARE(table.objects.size(), 2);
        QCOMPARE(table.objects[0].expression, QString("LOWER(\"EMAIL\"), \"ORG\" DESC"));
        QVERIFY(db.indexSql.contains("ALL_IND_EXPRESSIONS", Qt::CaseInsensitive));
        QVERIFY(db.indexSql.contains("column_position=c.column_position", Qt::CaseInsensitive));
        QVERIFY(table.objects[0].protectedReason.isEmpty());
        for (auto &object : table.objects) object.originalName.clear();
        const auto ddl = tableChangeSql(p, before, table).join('\n');
        QVERIFY2(ddl.contains("CREATE UNIQUE INDEX \"OPS\".\"IX_FIND\""), qPrintable(ddl));
        QVERIFY(ddl.contains("LOWER(\"EMAIL\"), \"ORG\" DESC"));
        QVERIFY(ddl.contains("CREATE INDEX \"OPS\".\"IX_ORG\""));
        QVERIFY(!ddl.contains("SYS_NC") && !ddl.contains(" USING "));
        er::ImportOptions opts;
        opts.schema = "OPS";
        const auto project = er::reverse(db, p, opts, cancellation()).project;
        QCOMPARE(project.entities.size(), 1);
        const auto &objects = project.entities.front().table.objects;
        QCOMPARE(objects.size(), 1);
        QCOMPARE(objects.front().expression, QString("LOWER(\"EMAIL\") DESC, \"ORG\""));
        QCOMPARE(objects.front().columns, QStringList{"ORG"});
        QVERIFY(db.indexSql.contains("e.column_position=k.column_position"));
        db.missing = true;
        const auto partial = er::reverse(db, p, opts, cancellation()).project;
        const auto &incomplete = partial.entities.front().table.objects.front();
        QVERIFY(!incomplete.protectedReason.isEmpty() && incomplete.expression.isEmpty());
        readTableDetails(db, p, before, cancellation());
        QVERIFY(!before.objects[0].protectedReason.isEmpty());
        QVERIFY(!before.objects[0].expression.contains("SYS_NC"));
        QVERIFY(before.objects[0].expression.isEmpty());
    }

    void damengSpecialIndexDefinition() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        auto table = makeTable("ROADS", {{"ID", "INTEGER"}, {"PATH", "SYSGEO.ST_LINESTRING"}});
        table.node.schema = "MAPS";
        for (const QString method : {"SPATIAL", "BITMAP"}) {
            const auto sql = "CREATE " + method + " INDEX \"MAPS\".\"IX\" ON \"MAPS\".\"ROADS\" (\"PATH\")";
            TableObject index;
            index.name = "IX";
            index.method = "NORMAL";
            parseIndexDefinition(index, sql, profile.driver);
            QCOMPARE(index.method, method);
            QCOMPARE(index.expression, QString("\"PATH\""));
            QVERIFY(index.sql.isEmpty());
            auto added = table;
            added.objects.append(index);
            const auto statements = tableChangeSql(profile, table, added);
            QVERIFY2(statements.join('\n').contains(sql), qPrintable(statements.join('\n')));
            added.objects.first().unique = true;
            QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile, table, added), std::runtime_error);
            added.objects.first().unique = false;
            if (method == "SPATIAL") {
                added.objects.first().expression = "ID, PATH";
                QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile, table, added), std::runtime_error);
            }
            added.objects.first() = index;
            added.objects.first().originalName = "IX";
            er::Project source;
            source.driver = profile.driver;
            source.schema = table.node.schema;
            source.add(added, true);
            auto target = source;
            target.entities.first().table.objects.first().method = "NORMAL";
            const auto comparison = compareSchemaProjects(source, target);
            QCOMPARE(comparison.modifiedCount, 1);
            const auto sync = generateSchemaSyncSql(profile, comparison, {"ROADS"}, false);
            QVERIFY2(sync.join('\n').contains(sql), qPrintable(sync.join('\n')));
        }
        TableObject ordinary;
        ordinary.method = "NORMAL";
        parseIndexDefinition(ordinary, "CREATE INDEX \"SPATIAL\" ON roads (path)", profile.driver);
        QCOMPARE(ordinary.method, QString("NORMAL"));
    }

    void postgresIndexDefinitionRoundTrip() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = "shop";
        PgCatalogFixture db;
        db.version = "15.4";
        const QString keys = "(COALESCE(id, '-1'::integer::double precision)), id DESC NULLS LAST";
        db.indexDdl = "CREATE UNIQUE INDEX ix ON public.orders USING btree (" + keys +
                      ") INCLUDE (note) NULLS NOT DISTINCT WITH (fillfactor='85') WHERE note <> ' WHERE x; '";
        er::ImportOptions opts;
        opts.schema = "public";
        const auto source = er::reverse(db, profile, opts, cancellation()).project;
        QCOMPARE(source.entities.size(), 1);
        const auto &table = source.entities.first().table;
        QCOMPARE(table.objects.size(), 1);
        const auto &index = table.objects.first();
        QCOMPARE(index.expression, keys);
        QCOMPARE(index.predicate, QString("note <> ' WHERE x; '"));
        QCOMPARE(index.includedColumns, QStringList{"note"});
        QVERIFY(index.nullsNotDistinct);
        QCOMPARE(parseIndexToIr(index, profile.driver).includeColumns, QStringList{"note"});
        QCOMPARE(index.indexStorageParameters, QString("fillfactor='85'"));
        QVERIFY(tableDefinitionFromJson(tableDefinitionJson(table)).objects == table.objects);
        auto target = source;
        target.entities.first().table.objects.first().includedColumns.clear();
        QCOMPARE(compareSchemaProjects(source, target).modifiedCount, 1);
        target.entities.clear();
        const auto ddl = generateSchemaSyncSql(profile, compareSchemaProjects(source, target),
                                               {"orders"}, false).join('\n');
        QVERIFY2(ddl.contains("(" + keys + ") INCLUDE (\"note\") NULLS NOT DISTINCT WITH "
                             "(fillfactor='85') WHERE note <> ' WHERE x; '"), qPrintable(ddl));
        auto changed = table;
        changed.objects.first().indexStorageParameters = "fillfactor=75) WHERE (true";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile, table, changed), std::runtime_error);
        changed = table;
        changed.objects.first().nullsNotDistinct = false;
        const auto alter = tableChangeSql(profile, table, changed).join('\n');
        QVERIFY(alter.contains("INCLUDE (\"note\")"));
        QVERIFY(!alter.contains("NULLS NOT DISTINCT"));
        TableObject other;
        parseIndexDefinition(other, "CREATE INDEX i ON ONLY \"数据\".orders USING btree "
                                   "(lower(' WHERE a,(b)'::text), id) TABLESPACE \"My Space\";", profile.driver);
        QCOMPARE(other.expression, QString("lower(' WHERE a,(b)'::text), id"));
        QCOMPARE(other.tablespace, QString("My Space"));
        QVERIFY(other.predicate.isEmpty());
        TableObject unsupported;
        parseIndexDefinition(unsupported, "CREATE INDEX i ON orders (id) UNKNOWN (note)", profile.driver);
        QVERIFY(!unsupported.sql.isEmpty());
        QVERIFY(unsupported.expression.isEmpty());
    }

    void postgresArrayCastIndexKeepsEveryKey() {
        using namespace quesail;
        const QString keys = "(((note)::text = ANY ((ARRAY['one, two'::character varying, "
                             "'é,(x)'::character varying])::text[]))) DESC, id DESC";
        for (const auto kind : {DatabaseKind::HighGo, DatabaseKind::PostgreSQL}) {
            TableObject index;
            parseIndexDefinition(index, "CREATE INDEX ix ON public.orders USING btree (" + keys +
                                        ") INCLUDE (\"说明,一\", \"a\"\"b\") WHERE (id > 0)", kind);
            QCOMPARE(index.expression, keys);
            QCOMPARE(index.includedColumns, QStringList({"说明,一", "a\"b"}));
            QCOMPARE(index.predicate, QString("(id > 0)"));
            QVERIFY(index.sql.isEmpty());
        }
    }

    void postgresPartitionedTableDefinition() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = "shop";
        auto node = makeTable("orders", {{"id", "integer"}}).node;
        node.schema = "public";
        node.database = profile.database;
        PgCatalogFixture db;
        db.version = "PostgreSQL 16.2";
        db.partitionKey = "RANGE (id)";
        const auto read = [&] { return readTableDefinition(db, profile, node, cancellation(), true); };
        auto table = read();
        QVERIFY(table.node.tableProperties.value("partitionedTable").toBool());
        QCOMPARE(table.partitions.size(), 2);
        const auto &first = table.partitions.first();
        QCOMPARE(first.name, QString("\"archive\".\"orders.1\""));
        QCOMPARE(first.partitioningType, db.partitionKey);
        QCOMPARE(first.subpartitioningType, QString("HASH (id)"));
        QCOMPARE(first.highValue, QString("FOR VALUES FROM (1) TO (20)"));
        QCOMPARE(first.tablespace, QString("fast"));
        QCOMPARE(first.numRows, 12);
        QCOMPARE(table.partitions.last().highValue, QString("DEFAULT"));
        const auto ddl = createTableSql(profile, table);
        QVERIFY2(ddl.contains("PARTITION BY RANGE (id) TABLESPACE "), qPrintable(ddl));
        db.partitionKey = R"(LIST ((lower("region;id"))))";
        const auto other = read();
        QVERIFY(!sameTableStructure(table, other));
        QVERIFY(createTableSql(profile, other).contains("PARTITION BY " + db.partitionKey));
        for (const auto &bad : {"HASH (id); SELECT 1", "RANGE (id) -- tail", "LIST (id", "RANGE (id) WITH (x)",
                                "NOT_RANGE (id)", "HASH ()", "HASH (id), (id)"}) {
            db.partitionKey = bad;
            QVERIFY_EXCEPTION_THROWN(createTableSql(profile, read()), std::runtime_error);
        }
        db.partitionKey.clear();
        db.requests.clear();
        QVERIFY(!createTableSql(profile, read()).contains("PARTITION BY"));
        QVERIFY(!db.requests.join(" ").contains("ch.relpartbound"));
        db.version = "9.6.24";
        db.requests.clear();
        read();
        QVERIFY(!db.requests.join(" ").contains("pg_get_partkeydef"));
    }

    void postgresPartitionedTableSqlGenerationAndScoping() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("postgres");
        auto node = makeTable(QStringLiteral("orders"), {{QStringLiteral("id"), QStringLiteral("integer")}}).node;
        node.database = QStringLiteral("analytics");
        node.schema.clear();
        node.tableProperties.insert(QStringLiteral("partitionedTable"), true);

        const auto scoped = scopeDatabase(profile, node);
        QCOMPARE(scoped.database, QStringLiteral("analytics"));

        PgCatalogFixture db;
        db.version = QStringLiteral("PostgreSQL 16.2");
        db.partitionKey = QStringLiteral("RANGE (id)");
        db.emitPartitionSpec = true;

        const auto table = readTableDefinition(db, scoped, node, cancellation(), true);
        QCOMPARE(table.node.schema, QStringLiteral("public"));
        QVERIFY(!table.columns.isEmpty());
        QVERIFY(table.partitionSpec.enabled);
        QVERIFY(db.requests.contains(QStringLiteral("SELECT current_schema()")));
        QVERIFY(db.requests.join(QLatin1Char(' ')).contains(QStringLiteral("FROM pg_catalog.pg_attribute")));

        for (auto tmpl : {StatementTemplate::Select, StatementTemplate::Insert,
                          StatementTemplate::Update, StatementTemplate::Delete}) {
            const QString stmt = statementTemplate(scoped, table, tmpl);
            QVERIFY2(!stmt.trimmed().isEmpty(), qPrintable(stmt));
        }

        const QString createDdl = readCatalogDdl(db, scoped, table.node, CatalogDdl::Create, cancellation());
        QVERIFY2(createDdl.contains(QStringLiteral("CREATE TABLE \"public\".\"orders\"")), qPrintable(createDdl));
        QVERIFY2(createDdl.contains(QStringLiteral("PARTITION BY RANGE (\"id\")")), qPrintable(createDdl));
        QVERIFY2(createDdl.contains(QStringLiteral("PARTITION OF \"public\".\"orders\"")), qPrintable(createDdl));
    }

    void postgresViewCommentsRoundTrip() {
        using namespace quesail;
        for (auto kind : {DatabaseKind::PostgreSQL,DatabaseKind::Kingbase,DatabaseKind::UxDb,DatabaseKind::GaussDb}) {
            ConnectionProfile profile;
            profile.driver = kind;
            profile.database = "app";
            er::Project source;
            source.driver = kind;
            source.schema = "archive";
            source.database = profile.database;
            auto target = source;
            target.schema = "public";
            auto view = makeTable("summary", {{"c\"ode","integer"}});
            view.node.kind = "view";
            view.node.schema = source.schema;
            view.rawSql = "SELECT 1 AS \"c\"\"ode\"";
            view.comment = "team's snapshot";
            view.columns[0].comment = "path\\file";
            source.add(view, true);
            const auto full = er::ddl(source, false);
            QCOMPARE(full.size(), 3);
            QVERIFY(full[1].contains("COMMENT ON VIEW \"archive\".\"summary\" IS E'team''s snapshot'"));
            QVERIFY(full[2].contains("COMMENT ON COLUMN \"archive\".\"summary\".\"c\"\"ode\" IS E'path\\\\file'"));
            const auto sync = [&](bool ignore = false) {
                SchemaCompareOptions options;
                options.ignoreComments = ignore;
                return generateSchemaSyncSql(profile, compareSchemaProjects(source,target,options), {"summary"});
            };
            QCOMPARE(sync().size(), 3);
            QVERIFY(sync().at(1).contains("\"public\".\"summary\""));
            QCOMPARE(sync(true).size(), 1);
            view.node.schema = target.schema;
            target.add(view, true);
            QVERIFY(sync().isEmpty());
            source.entities[0].table.columns[0].comment.clear();
            const auto removal = sync();
            QCOMPARE(removal.size(), 1);
            QVERIFY(removal.first().startsWith("COMMENT ON COLUMN ") && removal.first().endsWith(" IS NULL"));
            QVERIFY(sync(true).isEmpty());
            source.entities[0].table.comment.clear();
            QCOMPARE(sync().size(), 2);
            const auto changes = er::ddl(source, true);
            QCOMPARE(changes.size(), 2);
            QVERIFY(changes.first().startsWith("COMMENT ON VIEW "));
            source.entities[0].table.rawSql = "SELECT 2 AS \"c\"\"ode\"";
            QCOMPARE(sync().size(), 3);
            QCOMPARE(sync(true).size(), 1);
            QVERIFY(sync(true).first().startsWith("CREATE OR REPLACE VIEW "));
        }
    }

    void gaussSchemaCompareUsesPostgresCatalog() {
        using namespace quesail;
        for (auto kind : {DatabaseKind::GaussDb, DatabaseKind::OpenGauss, DatabaseKind::MogDb}) {
            ConnectionProfile profile;
            profile.driver = kind;
            profile.database = "shop";
            PgCatalogFixture db;
            db.version = "GaussDB 505.2";
            db.indexDdl = "CREATE UNIQUE INDEX ix ON public.orders USING btree (lower(note), id DESC) WHERE id > 1";
            er::ImportOptions opts;
            opts.schema = "company's";
            const auto source = er::reverse(db, profile, opts, cancellation()).project;
            const auto queries = db.requests.join('\n');
            QVERIFY2(!queries.contains("sqlite", Qt::CaseInsensitive), qPrintable(queries));
            QVERIFY(queries.contains("pg_namespace") && queries.contains("company''s"));
            QVERIFY(queries.contains("generate_subscripts") && queries.contains("pg_get_indexdef"));
            QVERIFY(!queries.contains("LATERAL") && !queries.contains("WITH ORDINALITY"));
            QVERIFY(!queries.contains("indnkeyatts") && !queries.contains("attidentity"));
            QCOMPARE(source.entities.size(), 1);
            const auto &table = source.entities.front().table;
            QCOMPARE(table.columns.size(), 2);
            QCOMPARE(table.objects.size(), 1);
            QCOMPARE(table.objects.first().expression, QString("lower(note), id DESC"));
            QCOMPARE(table.objects.first().predicate, QString("id > 1"));
            auto target = source;
            target.entities[0].table.columns[1].comment = "other";
            SchemaCompareOptions options;
            options.ignoreComments = true;
            QCOMPARE(compareSchemaProjects(source, target, options).identicalCount, 1);
        }
    }

    void renamedPostgresCatalogScopesAndIndexes() {
        using namespace quesail;
        for (auto kind : {DatabaseKind::Kingbase,DatabaseKind::UxDb,DatabaseKind::PostgreSQL}) {
            ConnectionProfile profile;
            profile.driver = kind;
            profile.database = "shop";
            PgCatalogFixture db;
            db.version = "12.3";
            db.indexDdl = "CREATE UNIQUE INDEX ix ON public.orders USING btree (lower(note), id DESC) WHERE id > 1";
            er::ImportOptions opts;
            opts.schema = "pg_class's_$limit_$names_%1";
            const auto project = er::reverse(db, profile, opts, cancellation()).project;
            const QString prefix = kind == DatabaseKind::Kingbase ? "sys_catalog.sys_" :
                                   kind == DatabaseKind::UxDb ? "ux_catalog.ux_" : "pg_";
            QCOMPARE(project.entities.size(), 1);
            const auto &table = project.entities.front().table;
            QCOMPARE(table.node.schema, opts.schema);
            QCOMPARE(table.columns.size(), 2);
            QCOMPARE(table.objects.size(), 1);
            QCOMPARE(table.objects.front().expression, QString("lower(note), id DESC"));
            QCOMPARE(table.objects.front().predicate, QString("id > 1"));
            for (const auto &query : db.requests) {
                QVERIFY2(query.contains("pg_class''s_$limit_$names_%1"), qPrintable(query));
                QVERIFY2(query.contains(prefix + "class"), qPrintable(query));
                QVERIFY(!query.contains("sqlite_schema"));
            }
            const auto queries = db.requests.join('\n');
            for (const auto &suffix : {"namespace", "get_viewdef", "get_expr", "attribute", "get_indexdef", "constraint"})
                QVERIFY2(queries.contains(prefix + suffix), suffix);
            if (kind == DatabaseKind::UxDb)
                QVERIFY(queries.contains("SELECT relname FROM ux_catalog.ux_class"));
            if (kind == DatabaseKind::Kingbase)
                QVERIFY(queries.contains("obj_description(t.oid,'sys_class')"));
        }
    }

    void postgresIndexMetadataUsesTableOidWithoutEmptyStringSentinel() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = "shop";
        auto node = makeTable("orders", {{"id","int"}}).node;
        node.kind = "table";
        node.schema = "team's";
        node.database = profile.database;
        PgCatalogFixture db;
        db.version = "PostgreSQL 10.23";
        db.indexDdl = "CREATE INDEX ix ON orders USING btree (id DESC)";
        const auto table = readTableDefinition(db, profile, node, cancellation(), true);
        QCOMPARE(table.objects.size(), 1);
        QCOMPARE(table.objects.front().name, QString("ix"));
        QCOMPARE(table.objects.front().expression, QString("id DESC"));
        const auto requests = db.requests.filter("indexdef(i.indexrelid)");
        QCOMPARE(requests.size(), 1);
        const auto index = requests.front();
        QVERIFY2(index.contains("i.indrelid=42"), qPrintable(index));
        QVERIFY(!index.contains("$1") && !index.contains("CASE WHEN") && !index.contains("team's"));
        QVERIFY(db.requests.join(" ").contains("team''s"));
    }

    void postgresCatalogQueriesFollowServerVersion() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = "shop";
        CatalogNode node;
        node.database = profile.database;
        node.schema = "public";
        node.kind = "table";
        node.name = node.object = "orders";
        for (const auto &version : {"9.2.4", "PostgreSQL 9.2.4 on x86_64", "9.4.9", "9.6.24",
                                    "10.4", "11.4", "12.4", "17.1"}) {
            PgCatalogFixture db;
            db.version = version;
            const bool old = db.version.contains("9.2");
            const bool pre95 = old || db.version.startsWith("9.4");
            const bool identity = !db.version.contains("9.");
            const bool include = identity && !db.version.startsWith("10.");
            const bool generated = include && !db.version.startsWith("11.");
            for (bool design : {true, false}) {
                db.requests.clear();
                if (design) {
                    const auto table = readTableDefinition(db, profile, node, cancellation(), false);
                    QCOMPARE(table.columns.size(), 1);
                } else {
                    er::ImportOptions opts;
                    opts.schema = node.schema;
                    const auto imported = er::reverse(db, profile, opts, cancellation());
                    QCOMPARE(imported.project.entities.size(), 1);
                }
                const auto text = db.requests.join(" ");
                QCOMPARE(text.contains("a.attidentity"), identity);
                QCOMPARE(text.contains("a.attgenerated"), generated);
                QCOMPARE(text.contains("array_position"), !pre95);
                QCOMPARE(text.contains("generate_subscripts"), pre95);
                QVERIFY(text.contains("array_lower"));
                if (!design) {
                    QCOMPARE(text.contains("WITH ORDINALITY"), !old);
                    QCOMPARE(text.contains("LATERAL"), !old);
                    QCOMPARE(text.contains("indnkeyatts"), include);
                    if (old) {
                        QVERIFY(text.contains("c.conkey[k.position]"));
                        QVERIFY(text.contains("c.confkey[k.position]"));
                        QVERIFY(text.contains("i.indkey[k.position-1]"));
                    }
                }
            }
        }
    }

    void oracleCatalogComparesViewsAndMissingColumns() {
        using namespace quesail;
        class Catalog final : public Database {
        public:
            bool extra = true;
            QString version = "11.2.0.4";
            QString viewBody = "SELECT id FROM orders WHERE id >= 1";
            QStringList statements;
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                statements << sql;
                QueryResult r;
                if (sql.contains("FROM all_objects t"))
                    r.rows = {{"ORDERS",false,"",""},{"V_ACTIVE",true,"",""}};
                if (sql.contains("FROM all_tab_cols a")) {
                    r.rows = {{"ORDERS","ID","NUMBER",false,QVariant(),1,"","",0,"identifier","","PK_ORDERS"},
                              {"V_ACTIVE","ID","NUMBER",true,QVariant(),0,"","",0,"","",""}};
                    if (extra)
                        r.rows.append({"ORDERS","REF","NVARCHAR2(64)",true,QVariant(),0,"","",0,"note","",""});
                }
                if (sql.contains("constraint_type='C'")) {
                    r.rows = {{"ORDERS", "SYS_C" + version, "\"ID\" IS NOT NULL", 1, "GENERATED NAME"},
                              {"ORDERS", "CK_POS", "\"ID\" > 0", 1, "USER NAME"},
                              {"ORDERS", "CK_ID", "\"ID\" IS NOT NULL", 1, "USER NAME"}};
                }
                if (sql.contains("FROM all_views", Qt::CaseInsensitive))
                    r.rows = {{"V_ACTIVE", viewBody}};
                return r;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return version; }
        } db;
        ConnectionProfile p;
        p.driver = DatabaseKind::Oracle;
        er::ImportOptions options;
        options.schema = "OPS";
        const auto imported = er::reverse(db, p, options, cancellation());
        const auto &source = imported.project;
        QCOMPARE(source.entities.size(), 2);
        QCOMPARE(source.entities[1].table.rawSql, db.viewBody);
        QVERIFY(!imported.notices.join(" ").contains("Oracle"));
        QCOMPARE(source.entities[0].table.objects.size(), 2);
        QCOMPARE(source.entities[0].table.objects[1].name, QString("CK_ID"));
        const auto legacy = db.statements.join('\n').toLower();
        QVERIFY(legacy.contains("rownum <="));
        QVERIFY(!legacy.contains("fetch first"));
        QVERIFY(!legacy.contains("search_condition_vc"));
        QVERIFY(legacy.contains("view_name in ("));
        db.statements.clear();
        db.version = "19.0.0";
        const auto same = er::reverse(db, p, options, cancellation()).project;
        QCOMPARE(compareSchemaProjects(source, same).identicalCount, 2);
        db.extra = false;
        db.viewBody = "SELECT id FROM orders WHERE id >= 2";
        const auto changed = er::reverse(db, p, options, cancellation()).project;
        SchemaCompareOptions compare;
        compare.ignoreComments = true;
        const auto diff = compareSchemaProjects(source, changed, compare);
        QCOMPARE(diff.modifiedCount, 2);
        const auto ddl = generateSchemaSyncSql(p, diff, {"ORDERS", "V_ACTIVE"}).join('\n');
        QVERIFY2(ddl.contains("NVARCHAR2(64)"), qPrintable(ddl));
        QVERIFY2(ddl.contains("CREATE OR REPLACE VIEW"), qPrintable(ddl));
        QVERIFY(ddl.contains("WHERE id >= 1"));
        QVERIFY(!ddl.contains("WHERE id >= 2"));
        db.viewBody.clear();
        const auto unreadable = er::reverse(db, p, options, cancellation());
        QVERIFY(unreadable.notices.join(" ").contains("Oracle"));
        QVERIFY(unreadable.project.entities[1].table.rawSql.isEmpty());
        const auto incomplete = compareSchemaProjects(unreadable.project, source);
        QVERIFY_EXCEPTION_THROWN(generateSchemaSyncSql(p, incomplete, {"V_ACTIVE"}), std::runtime_error);
    }

    void mysqlCatalogOptions() {
        using namespace quesail;
        DefaultMetadata db;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.database = "live";
        const auto source = er::reverse(db, p, {}, cancellation()).project;
        QCOMPARE(source.entities[0].table.charset, QString("utf8mb4"));
        QCOMPARE(source.entities[0].table.engine, QString("InnoDB"));
        QCOMPARE(source.entities[0].table.rowFormat, QString("Dynamic"));
        er::Project empty;
        empty.driver = p.driver;
        empty.database = "stage";
        const auto create = generateSchemaSyncSql(p, compareSchemaProjects(source, empty), {"products"}).join('\n');
        QVERIFY2(create.contains("DEFAULT CHARACTER SET=utf8mb4", Qt::CaseInsensitive), qPrintable(create));
        QVERIFY(create.contains("COLLATE=utf8mb4_general_ci", Qt::CaseInsensitive));

    }

    void mysqlForeignKeyScopesAndMissingColumns() {
        using namespace quesail;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        const auto model = [&](const QString &name) {
            er::Project project;
            project.driver = p.driver;
            project.database = name;
            auto table = makeTable("items", {{"id","bigint"},{"parent_id","bigint"},{"owner_key","bigint"}});
            table.node.database = name;
            table.node.schema.clear();
            TableObject key;
            key.kind = TableObjectKind::ForeignKey;
            key.name = key.originalName = "fk_parent";
            key.columns << "parent_id";
            key.referenceSchema = name;
            key.referenceTable = "items";
            key.referenceColumns << "id";
            table.objects.append(key);
            project.add(table, true);
            return project;
        };
        auto a = model("live"), b = model("stage");
        QCOMPARE(compareSchemaProjects(a, b).identicalCount, 1);
        b.entities[0].table.columns.removeLast();
        auto diff = compareSchemaProjects(a,b);
        QCOMPARE(diff.modifiedCount, 1);
        p.database = "stage";
        const auto alter = generateSchemaSyncSql(p, diff, {"items"}).join('\n');
        QVERIFY2(alter.contains("ALTER TABLE") && alter.contains("owner_key"), qPrintable(alter));
        QVERIFY(!alter.contains("CREATE TABLE") && !alter.contains("FOREIGN KEY"));
        b = model("stage");
        b.entities[0].table.objects.front().referenceSchema = "external";
        QCOMPARE(compareSchemaProjects(a,b).modifiedCount, 1);
    }

    void sqlServerCatalogRetriesOnlyArithabortFailuresWithinLocalScope() {
        using namespace quesail;
        struct Fixture final : Database {
            QString failure = "1934: SET options 'ARITHABORT'";
            QStringList requests;
            bool cancelOnError = false;
            QString serverVersion() override { return "10.0"; }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString &sql,QueryLimits,const Cancellation &cancel) override {
                requests << sql;
                QueryResult r;
                const bool columns = sql.contains("TYPE_NAME(c.user_type_id)");
                const bool indexes = sql.contains("i.filter_definition");
                if ((columns || indexes) && !sql.startsWith("EXEC sys.sp_executesql ")) {
                    if (cancelOnError) cancel->store(true);
                    if (indexes) throw std::runtime_error(failure.toStdString());
                    r.error = failure;
                } else if (columns) {
                    r.rows = {{"id","int",0,QVariant(),4,10,0,0,0,1,QVariant(),56,QVariant(),QVariant(),QVariant()}};
                }
                return r;
            }
        } db;
        ConnectionProfile p;
        p.driver = DatabaseKind::SQLServer;
        auto node = makeTable("items", {{"id","int"}}).node;
        node.schema = "team's";
        node.kind = "table";
        const auto load = [&] { return readTableDefinition(db,p,node,cancellation(),true); };
        try {
            const auto table = load();
            QCOMPARE(table.columns.size(),1);
            QCOMPARE(table.columns.first().name,QString("id"));
        } catch (const std::exception &e) {
            QFAIL(e.what());
        }
        QCOMPARE(db.requests.filter("SET ARITHABORT ON").size(),2);
        for (int i = 0; i < db.requests.size(); ++i) {
            const auto &sql = db.requests[i];
            if (!sql.contains("SET ARITHABORT ON")) continue;
            QVERIFY(i > 0);
            const auto original = db.requests.at(i-1);
            QVERIFY(original.startsWith("SELECT "));
            QCOMPARE(sql,"EXEC sys.sp_executesql N'SET ARITHABORT ON; " + QString(original).replace("'","''") + "'");
            QVERIFY(sql.contains("team\x27\x27\x27\x27s"));
        }
        db.requests.clear();
        db.failure = "permission denied";
        QVERIFY_EXCEPTION_THROWN(load(),std::runtime_error);
        QCOMPARE(db.requests.size(),1);
        db.requests.clear();
        db.failure = "1934: SET options 'ARITHABORT'";
        db.cancelOnError = true;
        QVERIFY_EXCEPTION_THROWN(load(),std::runtime_error);
        QCOMPARE(db.requests.size(),1);
    }

    void sqlServerComputedColumnsPreserveExpressionsAndStorage() {
        using namespace quesail;
        struct Catalog final : Database {
            bool hidden = false;
            QString request;
            QString serverVersion() override { return "10.0.6000"; }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString &sql,QueryLimits,const Cancellation&) override {
                if (!sql.contains("sys.computed_columns"))
                    return {};
                request = sql;
                QueryResult r;
                r.rows = {
                    {"id","int",0,QVariant(),4,10,0,1,0,1,QVariant(),56,QVariant(),QVariant(),QVariant()},
                    {"hash","varbinary",1,QVariant(),32,0,0,0,1,0,QVariant(),165,QVariant(),
                     hidden ? QVariant() : QVariant("hashbytes('SHA2_256',CONVERT(varchar(20),[id]))"),1},
                    {"label","nvarchar",0,QVariant(),80,0,0,0,1,0,"Latin1_General_CI_AS",231,QVariant(),"CONVERT(nvarchar(40),[id])",0},
                    {"required","int",0,QVariant(),4,10,0,0,1,0,QVariant(),56,QVariant(),"[id]+1",1}
                };
                return r;
            }
        } db;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        auto node = makeTable("items", {{"id","int"}}).node;
        node.kind = "table";
        node.schema = "dbo";
        const auto table = readTableDefinition(db,profile,node,cancellation(),false);
        QCOMPARE(table.columns[1].generation, QString("STORED"));
        QCOMPARE(table.columns[2].generation, QString("VIRTUAL"));
        QVERIFY(db.request.contains("LEFT JOIN sys.computed_columns"));
        QVERIFY(db.request.contains("cc.is_persisted") && db.request.contains("cc.definition"));
        QVERIFY(db.request.contains("cc.object_id=c.object_id") && db.request.contains("cc.column_id=c.column_id"));
        const auto ddl = createTableSql(profile,table);
        QVERIFY2(ddl.contains("[hash] AS (hashbytes('SHA2_256',CONVERT(varchar(20),[id]))) PERSISTED,"),qPrintable(ddl));
        QVERIFY2(ddl.contains("[label] AS (CONVERT(nvarchar(40),[id])),"),qPrintable(ddl));
        QVERIFY2(ddl.contains("[required] AS ([id]+1) PERSISTED NOT NULL"),qPrintable(ddl));
        QVERIFY(!ddl.contains("[hash] varbinary"));
        QVERIFY(ddl.contains("[id] int IDENTITY"));
        db.hidden = true;
        const auto hidden = readTableDefinition(db,profile,node,cancellation(),false);
        QVERIFY(!hidden.columns[1].protectedReason.isEmpty());
        QVERIFY_EXCEPTION_THROWN(createTableSql(profile,hidden), std::runtime_error);
    }

    void mysqlCompatibleIndexesTolerateAbsentExpressionMetadata() {
        using namespace quesail;
        struct Catalog final : Database {
            QString version = "8.4.19";
            QString missing = "PXC-4518: Column 'EXPRESSION' not found in any table";
            int reads = 0, attempts = 0;
            QString serverVersion() override { return version; }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString &sql,QueryLimits,const Cancellation&) override {
                QueryResult r;
                if (sql.startsWith("SHOW CREATE TABLE")) {
                    r.rows = {{"inventory","CREATE TABLE inventory (code varchar(15), KEY ix(code))"}};
                }
                if (!sql.startsWith("SELECT index_name,non_unique,")) return r;
                ++reads;
                r.rows = {{"ix",1,1,"code",QVariant(),"A","BTREE","short code"}};
                if (sql.contains(",expression",Qt::CaseInsensitive)) {
                    ++attempts;
                    if (!missing.isEmpty()) r.error = missing;
                    else r.rows.push_back({"ix_fn",1,1,QVariant(),QVariant(),"A","BTREE","","lower(code)"});
                }
                return r;
            }
        };
        auto read = [](Catalog &db,DatabaseKind driver) {
            ConnectionProfile p;
            p.driver = driver;
            p.database = "shop";
            auto table = makeTable("inventory", {{"code","varchar(15)"}});
            table.node.database = p.database;
            table.node.kind = "table";
            readTableDetails(db,p,table,cancellation());
            return table.objects;
        };
        for (const auto driver : {DatabaseKind::MySQL,DatabaseKind::CustomMySql,DatabaseKind::PolarDbX}) {
            Catalog db;
            try {
                const auto indexes = read(db,driver);
                QCOMPARE(indexes.size(),1);
                QCOMPARE(indexes.first().name,QString("ix"));
                QVERIFY(indexes.first().expression.contains("code"));
                QCOMPARE(db.attempts,driver == DatabaseKind::PolarDbX ? 0 : 1);
                QCOMPARE(db.reads,db.attempts + 1);
            } catch (const std::exception &e) { QFAIL(e.what()); }
        }
        Catalog denied;
        denied.missing = "permission denied for EXPRESSION";
        QVERIFY_EXCEPTION_THROWN(read(denied,DatabaseKind::MySQL),std::runtime_error);
        QCOMPARE(denied.reads,1);
        Catalog modern;
        modern.missing.clear();
        const auto indexes = read(modern,DatabaseKind::MySQL);
        QCOMPARE(indexes.size(),2);
        QVERIFY(indexes.back().expression.contains("lower(code)"));
        QCOMPARE(modern.reads,1);
        Catalog legacy;
        legacy.version = "5.7.43";
        QCOMPARE(read(legacy,DatabaseKind::MySQL).size(),1);
        QCOMPARE(legacy.attempts,0);
    }

    void ddlKeepsCaseSensitiveNames() {
        using namespace quesail;
        for (auto k : {DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::OceanBaseOracle}) {
            ConnectionProfile profile;
            profile.driver = k;
            auto table = makeTable("TEST", {{"ID", "int"}, {"cName", "varchar(10)"}});
            table.node.schema = "OPS";
            QVERIFY(createTableSql(profile, table).contains("\"cName\" varchar(10)"));
            auto changed = table;
            changed.columns[1].type = "varchar(20)";
            const auto sql = tableChangeSql(profile, table, changed).join('\n');
            QVERIFY2(sql.contains("\"cName\" varchar(20)"), qPrintable(sql));
            if (k == DatabaseKind::Dameng) {
                QVERIFY2(sql.contains(" MODIFY (\"cName\" varchar(20))"), qPrintable(sql));
                QVERIFY(!sql.contains("ALTER COLUMN"));
            }
            QCOMPARE(formatIdentifierWithQuotingPolicy(k, "cName", false), QString("\"cName\""));
            QCOMPARE(formatIdentifierWithQuotingPolicy(k, "LEVEL", false), QString("\"LEVEL\""));
            QCOMPARE(formatIdentifierWithQuotingPolicy(k, "abc", false), QString("ABC"));
            QCOMPARE(formatIdentifierWithQuotingPolicy(k, "abc", true), QString("\"abc\""));
            QCOMPARE(quoteIdentifier("abc", k, IdentifierQuoting::Minimal), QString("\"abc\""));
        }
        QCOMPARE(formatIdentifierWithQuotingPolicy(DatabaseKind::PostgreSQL, "cName", false), QString("\"cName\""));
    }

    void sparkDdlIncludesTableAndFieldComments() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SparkSql;
        auto table = makeTable("orders", {{"id", "int"}, {"code", "string"}});
        table.columns.first().primaryKey = 0;
        table.columns.last().comment = "business code";
        table.comment = "daily orders";
        table.engine = "PARQUET";
        const auto sql = createTableSql(profile, table);
        QVERIFY2(sql.contains("string COMMENT 'business code'"), qPrintable(sql));
        QVERIFY2(sql.contains("USING PARQUET COMMENT 'daily orders'"), qPrintable(sql));
    }

    void sqlServerDefaultConstraintOrdering() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        auto table = makeTable("order", {{"id","int"},{"qty","int"}});
        table.node.schema = "dbo";
        table.columns[1].defaultExpression = "(1)";
        table.columns[1].defaultConstraint = "DF]qty";
        er::Project target;
        target.driver = profile.driver;
        target.schema = "dbo";
        target.add(table, true);
        auto source = target;
        auto &desired = source.entities[0].table.columns[1];
        desired.defaultExpression = "(10)";
        const auto sync = [&] {
            return generateSchemaSyncSql(profile, compareSchemaProjects(source, target), {"order"});
        };
        const auto defaults = sync();
        QCOMPARE(defaults.size(), 2);
        QVERIFY(defaults.first().endsWith("DROP CONSTRAINT [DF]]qty]"));
        QVERIFY(defaults.last().endsWith("ADD DEFAULT (10) FOR [qty]"));
        desired.type = "bigint";
        const auto combined = sync();
        QCOMPARE(combined.size(), 3);
        QVERIFY(combined[1].simplified().endsWith("ALTER COLUMN [qty] bigint NULL"));
        QCOMPARE(combined.last(), defaults.last());
        desired.defaultExpression.clear();
        QCOMPARE(sync(), combined.mid(0, 2));
        auto after = table;
        table.columns[1].defaultConstraint.clear();
        after.columns[1].name = "n'ew";
        after.columns[1].defaultExpression = "2";
        const auto rename = tableChangeSql(profile, table, after);
        QCOMPARE(rename.size(), 3);
        QVERIFY(rename[0].contains("sp_rename"));
        QVERIFY(rename[1].contains("c.name = N'n''ew'"));
        QVERIFY(rename[1].contains("QUOTENAME(@df)") && rename[1].contains("EXEC(@ddl)"));
        QVERIFY(rename[2].endsWith("ADD DEFAULT 2 FOR [n'ew]"));
        after = table;
        after.columns.removeLast();
        QCOMPARE(tableChangeSql(profile, table, after).first(),
                 buildSqlServerDropDefaultConstraintSql("[dbo].[order]", "qty"));
    }

    void jdbcColumnCommentsUseQualifiedIdentifiers() {
        using namespace quesail;
        for (auto k : {DatabaseKind::Kingbase, DatabaseKind::UxDb, DatabaseKind::GaussDb, DatabaseKind::PostgreSQL}) {
            ConnectionProfile profile;
            profile.driver = k;
            auto table = makeTable("table", {{"id","integer"}});
            table.node.schema = "public";
            auto after = table;
            TableColumn field;
            field.name = "column";
            field.type = "varchar(20)";
            field.comment = "O'Reilly";
            after.columns.append(field);
            const auto ddl = tableChangeSql(profile, table, after);
            QCOMPARE(ddl.size(), 2);
            auto fresh = after;
            fresh.exists = false;
            for (auto &c : fresh.columns) c.originalName.clear();
            const auto create = tableChangeSql(profile, {}, fresh);
            QCOMPARE(create.size(), 2);
            QCOMPARE(create.last(), ddl.last());
            QVERIFY2(ddl.first().contains("\"public\".\"table\" ADD \"column\" varchar(20)") &&
                     !ddl.first().contains("COMMENT"), qPrintable(ddl.first()));
            QVERIFY2(ddl.last().startsWith("COMMENT ON COLUMN \"public\".\"table\".\"column\" IS ") &&
                     ddl.last().endsWith("'O''Reilly'"), qPrintable(ddl.last()));
        }
    }

    void mysqlSyncIncludesEachSelectedTableOnce() {
        using namespace quesail;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.database = "shop";
        er::Project source;
        source.driver = p.driver;
        source.database = p.database;
        const auto empty = source;
        QStringList selected;
        for (int i = 0; i < 15; ++i) {
            const auto name = QString("orders_%1").arg(i);
            auto table = makeTable(name, {{"id", "int"}});
            table.node.schema.clear();
            table.node.database = p.database;
            source.add(table, true);
            selected << name;
        }
        const auto diff = compareSchemaProjects(source, empty);
        for (const int count : {0, 6, 15}) {
            const auto ddl = generateSchemaSyncSql(p, diff, selected.mid(0, count));
            QCOMPARE(ddl.size(), count);
            for (int i = 0; i < selected.size(); ++i)
                QCOMPARE(ddl.join('\n').count("`" + selected[i] + "`"), i < count ? 1 : 0);
        }
    }

    void mysqlNewColumnPreservesEncoding() {
        using namespace quesail;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.database = "shop";
        er::Project source;
        source.driver = p.driver;
        source.database = p.database;
        auto table = makeTable("orders", {{"id","int"},{"city","varchar(90)"}});
        table.node.schema.clear();
        table.node.database = p.database;
        table.columns[1].collation = "utf8mb4_general_ci";
        source.add(table, true);
        auto target = source;
        target.entities[0].table.columns.removeLast();
        target.entities[0].table.charset = "latin1";
        const auto alter = [&] {
            return generateSchemaSyncSql(p, compareSchemaProjects(source, target), {"orders"}).join('\n');
        };
        const auto ddl = alter();
        QVERIFY2(ddl.contains("varchar(90) CHARACTER SET utf8mb4 COLLATE "+quoteIdentifier("utf8mb4_general_ci", p.driver)), qPrintable(ddl));
        QVERIFY(!ddl.contains("DEFAULT CHARACTER SET"));
        source.entities[0].table.columns[1].type = "varchar(90) CHARACTER SET utf8mb4";
        QCOMPARE(alter().count("CHARACTER SET"), 1);
        source.entities[0].table.columns[1].type = "enum('charset','other')";
        QCOMPARE(alter().count("CHARACTER SET"), 1);
        source.entities[0].table.columns[1].type = "varchar(90)";
        source.entities[0].table.columns[1].collation.clear();
        QVERIFY(!alter().contains("CHARACTER SET"));
    }

    void oracleMissingColumnIndependentOfComments() {
        using namespace quesail;
        ConnectionProfile p;
        p.driver = DatabaseKind::Oracle;
        er::Project source;
        source.driver = p.driver;
        source.schema = "OPS";
        auto table = makeTable("CLIENT", {{"ID","NVARCHAR2(19)"},{"CODE","NVARCHAR2(255)"},{"REF","NVARCHAR2(64)"}});
        table.node.schema = source.schema;
        source.add(table, true);
        auto target = source;
        target.entities[0].table.columns[0].comment = "Identifier";
        SchemaCompareOptions opts;
        QCOMPARE(compareSchemaProjects(source, target, opts).modifiedCount, 1);
        opts.ignoreComments = true;
        QCOMPARE(compareSchemaProjects(source, target, opts).identicalCount, 1);
        target.entities[0].table.columns.removeLast();
        const auto diff = compareSchemaProjects(source, target, opts);
        QCOMPARE(diff.modifiedCount, 1);
        const auto ddl = generateSchemaSyncSql(p, diff, {"CLIENT"}).join('\n');
        QVERIFY2(ddl.contains("ADD (\"REF\" NVARCHAR2(64)") && !ddl.contains("COMMENT ON"), qPrintable(ddl));
    }

    void mysqlFamilyDefaultSync() {
        using namespace quesail;
        for (bool maria : {false, true}) {
            DefaultMetadata db;
            db.maria = maria;
            ConnectionProfile p;
            p.driver = maria ? DatabaseKind::MariaDB : DatabaseKind::MySQL;
            p.database = "shop";
            const auto source = er::reverse(db, p, {}, cancellation()).project;
            QCOMPARE(source.entities.size(), 1);
            er::Project target;
            target.driver = p.driver;
            target.database = p.database;
            const auto ddl = [&] {
                const auto result = compareSchemaProjects(source, target);
                return generateSchemaSyncSql(p, result, {"products"}, false).join('\n');
            };
            const auto create = ddl();
            QVERIFY(create.contains("AUTO_INCREMENT"));
            QVERIFY(create.contains("DEFAULT CURRENT_TIMESTAMP(6)"));
            const auto check = [maria](const QString &script) {
                if (maria) {
                    QVERIFY(script.contains("DEFAULT uuid()"));
                    QVERIFY(script.contains("DEFAULT concat('x','1')"));
                    QVERIFY(script.contains("DEFAULT 'active'"));
                } else {
                    QVERIFY(script.contains("DEFAULT (uuid())"));
                    QVERIFY(script.contains("DEFAULT 0x43555252454e545f54494d455354414d50"));
                    QVERIFY(script.contains("DEFAULT 0x616374697665"));
                    QVERIFY(script.contains("DEFAULT 0x6974277320206f6b"));
                    QVERIFY(script.contains("DEFAULT ''"));
                }
            };
            check(create);
            target = source;
            target.entities[0].table.columns.resize(1);
            const auto add = ddl();
            QVERIFY(add.contains(" ADD "));
            check(add);
            target = source;
            for (auto &column : target.entities[0].table.columns)
                if (!column.primaryKey && column.name != "time_stamp")
                    column.defaultExpression = "'old'";
            const auto alter = ddl();
            QVERIFY(alter.contains("ALTER TABLE"));
            check(alter);
        }
    }

    void mysqlCaseOnlyChangesPreserveData() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = "shop";
        const auto project = [&](const QString &name, const QString &type) {
            er::Project p;
            p.driver = profile.driver;
            p.database = profile.database;
            auto table = makeTable("events", {{"id", "int"}, {name, type}});
            table.node.schema.clear();
            table.node.database = p.database;
            p.add(table, true);
            return p;
        };
        const auto before = project("amount", "int(11)");
        for (bool insensitive : {false, true}) {
            SchemaCompareOptions options;
            options.caseInsensitiveNames = insensitive;
            for (const auto &type : {"int(11)", "int(15)"}) {
                const auto after = project("AMOUNT", type);
                const auto cmp = compareSchemaProjects(after, before, options);
                if (insensitive && QString(type) == "int(11)") {
                    QCOMPARE(cmp.modifiedCount, 0);
                    continue;
                }
                QCOMPARE(cmp.modifiedCount, 1);
                if (!insensitive) {
                    const auto &rename = cmp.diffs.front().properties.front();
                    QCOMPARE(rename.sourceValue, QString("AMOUNT"));
                    QCOMPARE(rename.targetValue, QString("amount"));
                }
                for (bool reverse : {false, true}) {
                    const auto ddl = generateSchemaSyncSql(profile, cmp, {"events"}, reverse).join('\n');
                    const QString from = reverse ? "`AMOUNT`" : "`amount`";
                    const QString to = insensitive ? from : (reverse ? "`amount`" : "`AMOUNT`");
                    const QString expected = "CHANGE COLUMN " + from + " " + to + " " + (reverse ? "int(11)" : type);
                    QVERIFY2(ddl.contains(expected), qPrintable(ddl));
                    QVERIFY(!ddl.contains("DROP COLUMN") && !ddl.contains(" ADD "));
                }
            }
        }
        // Swapping two existing names now succeeds via 3 separate phase-barriered ALTER TABLE statements.
        const auto table = before.entities.front().table;
        auto swap = table;
        std::swap(swap.columns[0].name, swap.columns[1].name);
        const auto swapSql = tableChangeSql(profile, table, swap);
        QCOMPARE(swapSql.size(), 3);
        QVERIFY2(swapSql[0].contains("__qs_rn_1"), qPrintable(swapSql.join('\n')));
        QVERIFY2(swapSql[2].contains("__qs_rn_1"), qPrintable(swapSql.join('\n')));
    }

    void mysqlEncodingAliasesAndTableOptions() {
        using namespace quesail;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = "shop";
        const auto project = [&](const QString &encoding, const QString &type) {
            er::Project p;
            p.driver = profile.driver;
            p.database = profile.database;
            auto table = makeTable("events", {{"id", "int"}, {"label", type}});
            table.node.schema.clear();
            table.node.database = p.database;
            table.charset = encoding;
            table.collation = encoding + "_general_ci";
            table.columns[1].collation = encoding + "_bin";
            p.add(table, true);
            return p;
        };
        SchemaCompareOptions options;
        options.ignoreTableOptions = false;
        const auto before = project("utf8mb3", "varchar(24)");
        const auto alias = project("utf8", "varchar(24)");
        QCOMPARE(compareSchemaProjects(alias, before, options).modifiedCount, 0);
        const auto wider = project("utf8mb4", "varchar(24)");
        QCOMPARE(compareSchemaProjects(wider, before, options).modifiedCount, 1);
        for (bool ignore : {false, true}) {
            options.ignoreTableOptions = ignore;
            const auto after = project(ignore ? "utf8mb4" : "utf8", "varchar(50)");
            const auto cmp = compareSchemaProjects(after, before, options);
            const auto sql = generateSchemaSyncSql(profile, cmp, {"events"}, false).join('\n');
            QVERIFY(sql.contains("varchar(50) COLLATE `utf8mb3_bin`"));
            QVERIFY(!sql.contains("DEFAULT CHARACTER SET"));
        }
    }

    void ignoredPropertiesSurviveColumnChanges() {
        using namespace quesail;
        DefaultMetadata db;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.database = "shop";
        auto target = er::reverse(db, p, {}, cancellation()).project;
        target.entities[0].table.columns[0].comment = "target_note";
        auto source = target;
        auto &id = source.entities[0].table.columns[0];
        id.type = "bigint";
        id.autoIncrement = false;
        id.comment = "source_note";
        SchemaCompareOptions opts;
        opts.ignoreComments = true;
        const auto ddl = [&](bool reverse) {
            const auto result = compareSchemaProjects(source, target, opts);
            return generateSchemaSyncSql(p, result, {"products"}, reverse).join('\n');
        };
        const auto forward = ddl(false);
        QVERIFY(forward.contains("bigint AUTO_INCREMENT"));
        QVERIFY(forward.contains("target_note"));
        const auto backward = ddl(true);
        QVERIFY(!backward.contains("AUTO_INCREMENT"));
        QVERIFY(backward.contains("source_note"));
        opts.ignoreComments = opts.ignoreAutoIncrement = false;
        QVERIFY(!ddl(false).contains("AUTO_INCREMENT"));
        QVERIFY(ddl(true).contains("AUTO_INCREMENT"));
    }

    void sqlFragmentsPreserveLiteralContent() {
        using namespace quesail;
        for (const auto &kind : {"type", "generated", "check", "predicate", "trigger", "view"}) {
            const auto project = [&](const QString &value) {
                er::Project p;
                p.driver = DatabaseKind::MySQL;
                p.database = "shop";
                auto table = makeTable("events", {{"id", "int"}, {"status", "varchar(32)"}});
                TableObject o;
                o.name = o.originalName = "rule";
                const QByteArray k(kind);
                if (k == "type")
                    table.columns[1].type = "enum(" + value + ",'B')";
                else if (k == "generated")
                    table.columns[1].generatedExpression = "concat(id," + value + ")";
                else if (k == "view") {
                    table.node.kind = "view";
                    table.rawSql = "SELECT " + value + " AS msg";
                } else {
                    if (k == "check") {
                        o.kind = TableObjectKind::Check;
                        o.expression = "status<>" + value;
                    } else if (k == "predicate") {
                        o.kind = TableObjectKind::Index;
                        o.predicate = "status=" + value;
                    } else {
                        o.kind = TableObjectKind::Trigger;
                        o.sql = "SET @x=" + value;
                    }
                    table.objects.append(o);
                }
                p.add(table, true);
                return p;
            };
            const auto base = project("'A B'");
            for (const auto &literal : {"'A  B'", "'a B'"})
                QVERIFY2(compareSchemaProjects(base, project(literal)).modifiedCount == 1, kind);
            QCOMPARE(compareSchemaProjects(base, base).modifiedCount, 0);
        }
    }

    void endToEndSqliteCompareGenerateApplyAndRecompare() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto source = sqliteFixture(dir.filePath(QStringLiteral("source.sqlite")));
        const auto target = sqliteFixture(dir.filePath(QStringLiteral("target.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(source);
            execSql(*srcDb, QStringLiteral("CREATE TABLE parent_orgs (id INTEGER PRIMARY KEY, org_name TEXT NOT NULL)"));
            execSql(*srcDb, QStringLiteral(
                "CREATE TABLE child_members ("
                "id INTEGER PRIMARY KEY, "
                "org_id INTEGER NOT NULL, "
                "member_name TEXT NOT NULL, "
                "CONSTRAINT fk_member_org FOREIGN KEY (org_id) REFERENCES parent_orgs(id) ON DELETE CASCADE)"));
            execSql(*srcDb, QStringLiteral(
                "CREATE TABLE items (id INTEGER PRIMARY KEY, title TEXT NOT NULL, qty INTEGER NOT NULL DEFAULT 0, note TEXT)"));
            execSql(*srcDb, QStringLiteral("CREATE INDEX idx_items_title ON items(title)"));
            execSql(*srcDb, QStringLiteral("CREATE TABLE same_tbl (id INTEGER PRIMARY KEY, code TEXT)"));
            execSql(*srcDb, QStringLiteral("CREATE VIEW active_items AS SELECT id, title FROM items"));
        }

        {
            auto dstDb = quesail::connectDatabase(target);
            execSql(*dstDb, QStringLiteral("CREATE TABLE obsolete_tbl (id INTEGER PRIMARY KEY, old_val TEXT)"));
            execSql(*dstDb, QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, title TEXT NOT NULL, qty TEXT)"));
            execSql(*dstDb, QStringLiteral("CREATE TABLE same_tbl (id INTEGER PRIMARY KEY, code TEXT)"));
        }

        const auto result = quesail::compareSchemas(source, QStringLiteral("main"), target, QStringLiteral("main"));
        QVERIFY(!result.cancelled);
        QCOMPARE(result.onlyInSourceCount, 3);
        QCOMPARE(result.onlyInTargetCount, 1);
        QCOMPARE(result.modifiedCount, 1);
        QCOMPARE(result.identicalCount, 1);

        QStringList selected;
        for (const auto &diff : result.diffs) {
            if (diff.kind != quesail::SchemaDiffKind::Identical)
                selected.append(diff.objectName);
        }

        const QStringList statements = quesail::generateSchemaSyncSql(target, result, selected, false);
        QVERIFY(!statements.isEmpty());

        const int parentIdx = findStatementIndex(statements, QStringLiteral("CREATE TABLE \"main\".\"parent_orgs\""));
        const int childIdx = findStatementIndex(statements, QStringLiteral("CREATE TABLE \"main\".\"child_members\""));
        QVERIFY(parentIdx >= 0);
        QVERIFY(childIdx >= 0);
        QVERIFY(parentIdx < childIdx);

        QVERIFY(findStatementIndex(statements, QStringLiteral("DROP TABLE \"main\".\"obsolete_tbl\"")) >= 0);
        QVERIFY(findStatementIndex(statements, QStringLiteral("CREATE VIEW \"main\".\"active_items\"")) >= 0);
        QVERIFY(findStatementIndex(statements, QStringLiteral("idx_items_title")) >= 0);

        const auto applied = quesail::applySchemaSyncSql(target, statements);
        QVERIFY2(applied.error.isEmpty(), qPrintable(applied.error));
        QVERIFY(!applied.cancelled);
        QCOMPARE(applied.appliedStatements, statements.size());

        const auto after = quesail::compareSchemas(source, QStringLiteral("main"), target, QStringLiteral("main"));
        QVERIFY(!after.cancelled);
        QCOMPARE(after.onlyInSourceCount, 0);
        QCOMPARE(after.onlyInTargetCount, 0);
        QCOMPARE(after.modifiedCount, 0);
        QCOMPARE(after.identicalCount, 5);
    }

    void topologicalOrderHandlesCreatesAndReverseDrops() {
        quesail::er::Project source;
        source.driver = quesail::DatabaseKind::SQLite;
        source.schema = QStringLiteral("main");

        auto grandParent = makeTable(QStringLiteral("a_grandparent"), {{QStringLiteral("id"), QStringLiteral("INTEGER")}});
        auto parent = makeTable(QStringLiteral("z_parent"), {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                                            {QStringLiteral("gp_id"), QStringLiteral("INTEGER")}});
        quesail::TableObject fkParent;
        fkParent.kind = quesail::TableObjectKind::ForeignKey;
        fkParent.name = fkParent.originalName = QStringLiteral("fk_gp");
        fkParent.columns = {QStringLiteral("gp_id")};
        fkParent.referenceTable = QStringLiteral("a_grandparent");
        fkParent.referenceColumns = {QStringLiteral("id")};
        parent.objects.push_back(fkParent);

        auto child = makeTable(QStringLiteral("b_child"), {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                                           {QStringLiteral("p_id"), QStringLiteral("INTEGER")}});
        quesail::TableObject fkChild;
        fkChild.kind = quesail::TableObjectKind::ForeignKey;
        fkChild.name = fkChild.originalName = QStringLiteral("fk_p");
        fkChild.columns = {QStringLiteral("p_id")};
        fkChild.referenceTable = QStringLiteral("z_parent");
        fkChild.referenceColumns = {QStringLiteral("id")};
        child.objects.push_back(fkChild);

        // Add in reverse alphabetical / child-first order to ensure topological sort drives ordering.
        source.add(child, true);
        source.add(parent, true);
        source.add(grandParent, true);

        quesail::er::Project target;
        target.driver = quesail::DatabaseKind::SQLite;
        target.schema = QStringLiteral("main");

        auto dropParent = makeTable(QStringLiteral("drop_parent"), {{QStringLiteral("id"), QStringLiteral("INTEGER")}});
        auto dropChild = makeTable(QStringLiteral("drop_child"), {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                                                  {QStringLiteral("dp_id"), QStringLiteral("INTEGER")}});
        quesail::TableObject fkDrop;
        fkDrop.kind = quesail::TableObjectKind::ForeignKey;
        fkDrop.name = fkDrop.originalName = QStringLiteral("fk_dp");
        fkDrop.columns = {QStringLiteral("dp_id")};
        fkDrop.referenceTable = QStringLiteral("drop_parent");
        fkDrop.referenceColumns = {QStringLiteral("id")};
        dropChild.objects.push_back(fkDrop);
        target.add(dropParent, true);
        target.add(dropChild, true);

        const auto cmp = quesail::compareSchemaProjects(source, target);
        QCOMPARE(cmp.onlyInSourceCount, 3);
        QCOMPARE(cmp.onlyInTargetCount, 2);

        quesail::ConnectionProfile targetProfile;
        targetProfile.driver = quesail::DatabaseKind::SQLite;

        QStringList all;
        for (const auto &d : cmp.diffs)
            all.append(d.objectName);

        const QStringList sql = quesail::generateSchemaSyncSql(targetProfile, cmp, all, false);

        const int dropChildIdx = findStatementIndex(sql, QStringLiteral("DROP TABLE \"main\".\"drop_child\""));
        const int dropParentIdx = findStatementIndex(sql, QStringLiteral("DROP TABLE \"main\".\"drop_parent\""));
        QVERIFY(dropChildIdx >= 0);
        QVERIFY(dropParentIdx >= 0);
        QVERIFY(dropChildIdx < dropParentIdx);

        const int gpIdx = findStatementIndex(sql, QStringLiteral("CREATE TABLE \"main\".\"a_grandparent\""));
        const int pIdx = findStatementIndex(sql, QStringLiteral("CREATE TABLE \"main\".\"z_parent\""));
        const int cIdx = findStatementIndex(sql, QStringLiteral("CREATE TABLE \"main\".\"b_child\""));
        QVERIFY(gpIdx >= 0 && pIdx >= 0 && cIdx >= 0);
        QVERIFY(gpIdx < pIdx);
        QVERIFY(pIdx < cIdx);
    }

    void renameDetectionAndOptionsWorkAsExpected() {
        quesail::er::Project source;
        source.driver = quesail::DatabaseKind::SQLite;
        source.schema = QStringLiteral("main");
        auto srcTbl = makeTable(QStringLiteral("users_v2"), {
            {QStringLiteral("id"), QStringLiteral("INTEGER")},
            {QStringLiteral("email"), QStringLiteral("TEXT")},
            {QStringLiteral("created_at"), QStringLiteral("TEXT")}
        });
        srcTbl.comment = QStringLiteral("new comment");
        source.add(srcTbl, true);

        quesail::er::Project target;
        target.driver = quesail::DatabaseKind::SQLite;
        target.schema = QStringLiteral("main");
        auto dstTbl = makeTable(QStringLiteral("users"), {
            {QStringLiteral("id"), QStringLiteral("INTEGER")},
            {QStringLiteral("email"), QStringLiteral("TEXT")},
            {QStringLiteral("created_at"), QStringLiteral("TEXT")}
        });
        target.add(dstTbl, true);

        quesail::SchemaCompareOptions opts;
        opts.detectRenames = true;
        opts.ignoreComments = true;
        const auto renamed = quesail::compareSchemaProjects(source, target, opts);
        QCOMPARE(renamed.modifiedCount, 1);
        QCOMPARE(renamed.onlyInSourceCount, 0);
        QCOMPARE(renamed.onlyInTargetCount, 0);
        QCOMPARE(renamed.diffs.first().objectName, QStringLiteral("users"));
        QCOMPARE(renamed.diffs.first().sourceMatchedName, QStringLiteral("users_v2"));
        QCOMPARE(renamed.diffs.first().properties.size(), 1);
        QCOMPARE(renamed.diffs.first().properties.first().property, QStringLiteral("表名"));

        opts.detectRenames = false;
        const auto separate = quesail::compareSchemaProjects(source, target, opts);
        QCOMPARE(separate.onlyInSourceCount, 1);
        QCOMPARE(separate.onlyInTargetCount, 1);
        QCOMPARE(separate.modifiedCount, 0);
    }

    void applySyncRollsBackOnErrorAndSupportsCancellation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto target = sqliteFixture(dir.filePath(QStringLiteral("rollback.sqlite")));

        const QStringList badBatch{
            QStringLiteral("CREATE TABLE keep_test (id INTEGER PRIMARY KEY)"),
            QStringLiteral("THIS IS INVALID SQL SYNTAX")
        };
        const auto failed = quesail::applySchemaSyncSql(target, badBatch);
        QVERIFY(!failed.error.isEmpty());
        QVERIFY(failed.rolledBack);
        QCOMPARE(failed.appliedStatements, 1);

        auto db = quesail::connectDatabase(target);
        const auto check = db->execute(
            QStringLiteral("SELECT name FROM sqlite_schema WHERE type='table' AND name='keep_test'"),
            {}, quesail::cancellation());
        QVERIFY(check.error.isEmpty());
        QVERIFY(check.rows.isEmpty());

        auto cancel = quesail::cancellation();
        cancel->store(true);
        const auto cancelled = quesail::applySchemaSyncSql(target, {QStringLiteral("CREATE TABLE t (id INT)")}, cancel);
        QVERIFY(cancelled.cancelled);
        QCOMPARE(cancelled.appliedStatements, 0);
    }
};

QTEST_GUILESS_MAIN(SchemaCompareTest)
#include "schema_compare_test.moc"

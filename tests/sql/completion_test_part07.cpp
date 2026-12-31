#include "completion_test_common.hpp"

void runCompletionSuitePart07() {
    auto c = fixture();
    c.objects={{CatalogObjectKind::Index,"app","public","idx_users_name","users",{}},
      {CatalogObjectKind::Sequence,"app","public","order_seq",{},{}},
      {CatalogObjectKind::Trigger,"app","public","users_audit","users",{}},
      {CatalogObjectKind::Type,"app","public","order_state",{},{}},
      {CatalogObjectKind::Schema,"app",{},"public",{},{}},
      {CatalogObjectKind::Database,"",{},"app",{},{}},
      {CatalogObjectKind::Index,"other","public","secret_index",{},{}}};
    auto materialized=c.tables.front();materialized.name="users_summary";materialized.kind=ObjectKind::MaterializedView;c.tables.push_back(materialized);
    expect(complete(Dialect::MySQL,"SHOW |",&c),"TABLES",CompletionKind::Keyword);
    expect(complete(Dialect::MySQL,"SHOW FULL |",&c),"COLUMNS",CompletionKind::Keyword);
    expect(complete(Dialect::MySQL,"SHOW GLOBAL |",&c),"VARIABLES",CompletionKind::Keyword);
    expect(complete(Dialect::MySQL,"SHOW TABLES FROM |",&c),"app",CompletionKind::Database);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM |",&c),"users",CompletionKind::Table);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM app.|",&c),"users",CompletionKind::Table);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM users FROM |",&c),"app",CompletionKind::Database);
    expect(complete(Dialect::MySQL,"SHOW COLUMNS FROM users WHERE F|",&c),"Field",CompletionKind::Column);
    check(!find(complete(Dialect::MySQL,"SHOW COLUMNS FROM users WHERE i|",&c),"id",CompletionKind::Column),"SHOW predicate leaked inspected table columns");
    expect(complete(Dialect::MySQL,"SHOW FULL TABLES FROM app WHERE T|",&c),"Table_type",CompletionKind::Column);
    expect(complete(Dialect::MySQL,"SHOW CREATE PROCEDURE |",&c),"process_order",CompletionKind::Procedure);
    expect(complete(Dialect::MySQL,"DESCRIBE |",&c),"users",CompletionKind::Table);
    {
      auto catalog = c;
      auto table = c.tables.front();
      table.database = "archive";
      table.schema = "dbo";
      table.name = "stored_orders";
      catalog.tables.push_back(table);
      catalog.objects.push_back({CatalogObjectKind::Database, "", "", "archive", "", ""});
      catalog.objects.push_back({CatalogObjectKind::Schema, "archive", "", "dbo", "", ""});
      catalog.routines.push_back({"archive", "dbo", "process_orders", 1, 1, true, false});
      const auto ms = Dialect::SQLServer;
      expect(complete(ms, "SELECT * FROM arch|", &catalog), "archive", CompletionKind::Database);
      expect(complete(ms, "SELECT * FROM archive.db|", &catalog), "dbo", CompletionKind::Schema);
      expect(complete(ms, "SELECT * FROM [archive].[dbo].sto|", &catalog), "stored_orders", CompletionKind::Table);
      expect(complete(ms, "SELECT t.Disp| FROM archive.dbo.stored_orders t", &catalog),
             "DisplayName", CompletionKind::Column);
      expect(complete(ms, "EXEC [archive].[dbo].process_o|", &catalog), "process_orders", CompletionKind::Procedure);
      catalog.routines.push_back({"archive", "archive", "archive_calc", 1, 1, false, false});
      catalog.routines.push_back({"archive", "archive", "archive_proc", 1, 1, true, false});
      expect(complete(Dialect::MySQL, "SELECT archive.archive_ca|", &catalog), "archive_calc", CompletionKind::Function);
      expect(complete(Dialect::MySQL, "CALL archive.archive_pr|", &catalog), "archive_proc", CompletionKind::Procedure);
      expect(complete(Dialect::MySQL, "SHOW CREATE FUNCTION archive.archive_ca|", &catalog),
             "archive_calc", CompletionKind::Function);
    }
    auto view = c.tables.front();
    view.name = "user_view";
    view.kind = ObjectKind::View;
    c.tables.push_back(view);
    expect(complete(Dialect::MySQL, "DESCRIBE app.us|", &c), "users", CompletionKind::Table);
    expect(complete(Dialect::MySQL, "DESC app.user_view Disp|;", &c), "DisplayName", CompletionKind::Column);
    expect(complete(Dialect::MariaDB, "DESCRIBE users na|;", &c), "name", CompletionKind::Column);
    expect(complete(Dialect::MySQL, "EXPLAIN app.orders usrid|;", &c), "user_id", CompletionKind::Column);
    const auto quotedDescribe = complete(Dialect::MySQL, "DESCRIBE app.users `Display|`;", &c);
    const auto *described = find(quotedDescribe, "DisplayName", CompletionKind::Column);
    check(described && described->insertText == "`DisplayName`", "DESCRIBE lost the quoted column spelling");
    check(!find(complete(Dialect::MySQL, "DESC users |;", &c), "user_id", CompletionKind::Column),
          "DESCRIBE exposed columns from the wrong table");
    expect(complete(Dialect::MySQL, "SHOW CREATE TABLE |", &c), "users", CompletionKind::Table);
    expect(complete(Dialect::MySQL, "SHOW CREATE TABLE app.|", &c), "users", CompletionKind::Table);
    expect(complete(Dialect::MySQL, "SHOW CREATE TABLE app.user_v|", &c), "user_view", CompletionKind::View);
    expect(complete(Dialect::MySQL, "ALTER TABLE sales EXCHANGE PARTITION p0 WITH TABLE app.us|", &c),
           "users", CompletionKind::Table);
    check(!find(complete(Dialect::MySQL, "ALTER TABLE sales EXCHANGE PARTITION p0 WITH TABLE app.user_v|", &c),
                "user_view", CompletionKind::View), "EXCHANGE PARTITION should offer base tables");
    {
      auto catalog = c;
      auto view = c.tables.back();
      auto table = c.tables.front();
      catalog.tables.clear();
      for (int i = 0; i < 40; ++i) {
        view.name = "users_view_" + std::to_string(i);
        catalog.tables.push_back(view);
      }
      catalog.tables.push_back(table);
      auto other = table;
      other.database = "archive";
      other.name = "users_history";
      catalog.tables.push_back(other);
      CompletionOptions opts;
      opts.maxCatalogEntries = 4;
      const auto input = std::string("ALTER TABLE sales EXCHANGE PARTITION p0 WITH TABLE users");
      expect(completeSql(Dialect::MySQL, input, input.size(), &catalog,
                         {"app", "public", Dialect::MySQL}, opts),
             "users", CompletionKind::Table);
      expect(complete(Dialect::MySQL, "SELECT * FROM archive.us|", &catalog),
             "users_history", CompletionKind::Table);
      check(!find(complete(Dialect::MySQL, "SELECT * FROM us|", &catalog),
                  "users_history", CompletionKind::Table), "cross-database candidate leaked into unqualified lookup");
    }
    {
      for (const auto ext : {SqlExtension::None, SqlExtension::OpenGauss}) {
        LanguageOptions lang;
        lang.extension = ext;
        CompletionOptions opts;
        opts.language = lang;
        const std::string fromSql = "select * FROM or";
        const auto withCat = completeSql(Dialect::PostgreSQL, fromSql, fromSql.size(), &c,
                                         {"app", "public", Dialect::PostgreSQL}, opts);
        expect(withCat, "orders", CompletionKind::Table);
        check(!find(withCat, "OR", CompletionKind::Keyword), "FROM relation slot leaked OR keyword");
        check(!find(withCat, "ORDER BY", CompletionKind::Keyword), "FROM relation slot leaked ORDER BY keyword");
        const auto emptyCat = completeSql(Dialect::PostgreSQL, fromSql, fromSql.size(), nullptr,
                                          {"app", "public", Dialect::PostgreSQL}, opts);
        check(!find(emptyCat, "OR", CompletionKind::Keyword), "empty-catalog FROM slot leaked OR keyword");
        check(!find(emptyCat, "ORDER BY", CompletionKind::Keyword), "empty-catalog FROM slot leaked ORDER BY keyword");
        const std::string joinSql = "SELECT * FROM users JOIN or";
        const auto joinEmpty = completeSql(Dialect::PostgreSQL, joinSql, joinSql.size(), nullptr,
                                           {"app", "public", Dialect::PostgreSQL}, opts);
        check(!find(joinEmpty, "OR", CompletionKind::Keyword), "JOIN relation slot leaked OR keyword");
        check(!find(joinEmpty, "ORDER BY", CompletionKind::Keyword), "JOIN relation slot leaked ORDER BY keyword");
      }
    }
    {
      LanguageOptions ogLang;
      ogLang.extension = SqlExtension::OpenGauss;
      CompletionOptions ogOpts;
      ogOpts.language = ogLang;
      LanguageOptions pgLang;
      pgLang.extension = SqlExtension::None;
      CompletionOptions pgOpts;
      pgOpts.language = pgLang;

      const std::string fnHeader = "CREATE OR REPLACE FUNCTION public.f() RETURNS integer ";
      const auto ogHeaderItems = completeSql(Dialect::PostgreSQL, fnHeader, fnHeader.size(), &c,
                                             {"app", "public", Dialect::PostgreSQL}, ogOpts);
      for (const char *kw : {"FENCED", "NOT FENCED", "SHIPPABLE", "NOT SHIPPABLE", "PACKAGE", "PIPELINED"})
        expect(ogHeaderItems, kw, CompletionKind::Keyword);
      const auto pgHeaderItems = completeSql(Dialect::PostgreSQL, fnHeader, fnHeader.size(), &c,
                                             {"app", "public", Dialect::PostgreSQL}, pgOpts);
      for (const char *kw : {"FENCED", "SHIPPABLE", "PIPELINED"})
        check(!find(pgHeaderItems, kw, CompletionKind::Keyword),
              std::string("plain PostgreSQL routine header leaked ") + kw);

      const std::string nvSql = "SELECT nv";
      expect(completeSql(Dialect::PostgreSQL, nvSql, nvSql.size(), &c,
                         {"app", "public", Dialect::PostgreSQL}, ogOpts),
             "NVL", CompletionKind::Function);
      const std::string decSql = "SELECT dec";
      expect(completeSql(Dialect::PostgreSQL, decSql, decSql.size(), &c,
                         {"app", "public", Dialect::PostgreSQL}, ogOpts),
             "DECODE", CompletionKind::Function);
      const std::string listSql = "SELECT listag";
      expect(completeSql(Dialect::PostgreSQL, listSql, listSql.size(), &c,
                         {"app", "public", Dialect::PostgreSQL}, ogOpts),
             "LISTAGG", CompletionKind::Function);

      const std::string refSql = "REFRESH INC";
      expect(completeSql(Dialect::PostgreSQL, refSql, refSql.size(), &c,
                         {"app", "public", Dialect::PostgreSQL}, ogOpts),
             "INCREMENTAL MATERIALIZED VIEW", CompletionKind::Keyword);
    }
}

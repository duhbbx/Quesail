#include "quesail/sql/compiler/compiler.hpp"
#include "completion_test_common.hpp"

void runCompletionSuitePart06() {
    {
      constexpr auto pg=Dialect::PostgreSQL;
      MemoryCatalog large;
      for (int i=0;i<128;++i) {
        large.tables.push_back({"app","public","noise_"+std::to_string(i),{}});
        large.routines.push_back({"app","public","noise_fn_"+std::to_string(i),0,1,false,false});
        large.routines.push_back({"app","public","noise_proc_"+std::to_string(i),0,1,true,false});
      }
      large.tables.push_back({"app","archive","audit_snapshot_rollup",{{"id",ValueType::Integer}}});
      large.tables.push_back({"other","archive","audit_snapshot_secret",{}});
      large.routines.push_back({"app","archive","refresh_audit",1,1,false,false});
      large.routines.push_back({"app","archive","rebuild_rollups",1,1,true,false});
      large.tables.push_back({"app","public","noise",{}});
      large.routines.push_back({"app","public","noise_fn",1,1,false,false});
      large.routines.push_back({"app","public","noise_proc",1,1,true,false});
      CompletionOptions options;
      options.maxCatalogEntries=8;
      const auto request=[&](std::string sql) {
        return completeSql(pg,sql,sql.size(),&large,{"app","public",pg},options);
      };
      const auto table=request("SELECT * FROM archive.auditsnap");
      expect(table,"audit_snapshot_rollup",CompletionKind::Table);
      check(!find(table,"audit_snapshot_secret",CompletionKind::Table),
            "typed catalog search crossed the current database");
      expect(request("SELECT * FROM archive."),"audit_snapshot_rollup",CompletionKind::Table);
      const auto qualified=request("WITH audit_snapshot_cte AS (SELECT 1 AS id) SELECT * FROM archive.auditsnap");
      expect(qualified,"audit_snapshot_rollup",CompletionKind::Table);
      check(!find(qualified,"audit_snapshot_cte",CompletionKind::Table),"CTE was suggested under a schema qualifier");
      expect(request("SELECT archive.refresh_a"),"refresh_audit",CompletionKind::Function);
      expect(request("CALL archive.rebuild_"),"rebuild_rollups",CompletionKind::Procedure);
      const auto exactTable=request("SELECT * FROM noise");
      expect(exactTable,"noise",CompletionKind::Table);
      check(exactTable.items.front().label=="noise","exact table match lost priority after reaching the catalog cap");
      expect(request("SELECT noise_fn"),"noise_fn",CompletionKind::Function);
      expect(request("CALL noise_proc"),"noise_proc",CompletionKind::Procedure);
      const auto later=request("CREATE TABLE archive.audit_snapshot_local(id int); SELECT * FROM archive.auditsnap");
      expect(later,"audit_snapshot_local",CompletionKind::Table);
      expect(later,"audit_snapshot_rollup",CompletionKind::Table);
      const auto dropped=request("DROP TABLE archive.audit_snapshot_rollup; SELECT * FROM archive.auditsnap");
      check(!find(dropped,"audit_snapshot_rollup",CompletionKind::Table),
            "completion filtered before applying the script's DROP TABLE");
    }
    {
      for (auto dialect:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::MariaDB,Dialect::TiDB,
                         Dialect::OceanBase,Dialect::Oracle,Dialect::SQLite,Dialect::SQLServer}) {
        const auto then=complete(dialect,"SELECT CASE WHEN 2>1 TH|");
        expect(then,"THEN",CompletionKind::Keyword);
        check(then.items.front().label=="THEN","CASE THEN was not ranked first");
        const auto elseArm=complete(dialect,"SELECT CASE 1 WHEN 1 THEN 2 EL|");
        expect(elseArm,"ELSE",CompletionKind::Keyword);
        expect(complete(dialect,"SELECT CASE WHEN 2>1 THEN 4 ELSE 2 E|"),"END",CompletionKind::Keyword);
        const auto partial=complete(dialect,"SELECT CASE WHEN 3 BETWEEN 1 TH|");
        check(!find(partial,"THEN",CompletionKind::Keyword),"CASE suggested THEN before BETWEEN upper bound");
      }
      const auto pg=Dialect::PostgreSQL;
      auto catalog=fixture();
      expect(complete(pg, "SELECT TRIM(lea|)"), "LEADING", CompletionKind::Keyword);
      expect(complete(pg, "SELECT TRIM(LEADING 'x' fr|)"), "FROM", CompletionKind::Keyword);
      expect(complete(pg, "SELECT TRIM(BOTH 'x' FROM dis|) FROM users", &catalog),
             "DisplayName", CompletionKind::Column);
      const auto scope=complete(pg,"SELECT CASE WHEN id>0 THEN dis| FROM users",&catalog);
      expect(scope,"DisplayName",CompletionKind::Column);
      check(scope.parsedScope,"incomplete CASE discarded its SELECT scope");
      expect(complete(pg,"SELECT CASE WHEN id>0 THEN CASE WHEN id<3 THEN dis| FROM users",&catalog),
             "DisplayName",CompletionKind::Column);
      expect(complete(pg,"SELECT CASE WHEN id BETWEEN 1 AND 3 TH| FROM users",&catalog),"THEN",CompletionKind::Keyword);
      const auto alreadyThen=complete(pg,"SELECT CASE WHEN id>1 | THEN 2 END FROM users",&catalog);
      check(!find(alreadyThen,"THEN",CompletionKind::Keyword),"CASE suggested duplicating the following THEN");
      expect(complete(Dialect::MySQL,
                 "CREATE PROCEDURE p() BEGIN WHILE 1 DO SET @counter=1; END W|; END;"),
             "END WHILE;", CompletionKind::Keyword);
      expect(complete(Dialect::Oracle,
                 "CREATE PROCEDURE p AS BEGIN LOOP NULL; END L|; END;"),
             "END LOOP;", CompletionKind::Keyword);
      expect(complete(Dialect::PostgreSQL,
                 "DO $$ BEGIN CASE WHEN TRUE THEN NULL; END C|; END; $$;"),
             "END CASE;", CompletionKind::Keyword);
      expect(complete(Dialect::PostgreSQL,
                 "DO $$ BEGIN IF TRUE THEN NULL; EN|; END; $$;"),
             "END IF;", CompletionKind::Keyword);
      CompletionOptions duckRoutine;
      duckRoutine.language.extension = SqlExtension::DuckDb;
      const std::string duckCreate = "CREATE PRO";
      check(!find(completeSql(Dialect::PostgreSQL, duckCreate, duckCreate.size(), nullptr, {}, duckRoutine),
                  "PROCEDURE", CompletionKind::Snippet), "DuckDB completion leaked a PL/pgSQL template");
      expect(complete(Dialect::MySQL,"DELIMITER $$\nCREATE FUNCTION f(_id INT) RETURNS INT "
                      "BEGIN RETURN CASE WHEN _id>0 THEN _i| ELSE 0 END; END$$"),
             "_id",CompletionKind::Variable);
    }
    {
      const auto ora=Dialect::Oracle, ms=Dialect::SQLServer;
      const auto aggregates=complete(ora,"SELECT * FROM t PIVOT (co|");
      expect(aggregates,"COUNT",CompletionKind::Function);
      const auto *count=find(aggregates,"COUNT",CompletionKind::Function);
      check(count->insertText=="COUNT(*)" && count->selection==1,"Oracle PIVOT count did not select its argument");
      expect(complete(ms,"SELECT * FROM t PIVOT (count_b|"),"COUNT_BIG",CompletionKind::Function);
      const std::string oraclePivot="SELECT * FROM (SELECT 1 amount,2 sales_year FROM SYS.DUAL) PIVOT ";
      expect(complete(ora,oraclePivot+"(SUM(am|"),"AMOUNT",CompletionKind::Column);
      expect(complete(ora,oraclePivot+"(SUM(amount) AS total FO|"),"FOR",CompletionKind::Keyword);
      expect(complete(ora,oraclePivot+"(SUM(amount) FOR sal|"),"SALES_YEAR",CompletionKind::Column);
      expect(complete(ora,oraclePivot+"(SUM(amount) FOR sales_year I|"),"IN",CompletionKind::Keyword);
      const std::string tsqlPivot="SELECT * FROM (VALUES (1,2,2025)) s(user_id,amount,sales_year) PIVOT ";
      expect(complete(ms,tsqlPivot+"(SUM(a|) FOR sales_year IN ([2025])) p"),"amount",CompletionKind::Column);
      expect(complete(ms,tsqlPivot+"(SUM(amount) FOR s|;"),"sales_year",CompletionKind::Column);
      check(!find(complete(Dialect::PostgreSQL,"SELECT * FROM t PIVOT (count_b|"),
                  "COUNT_BIG",CompletionKind::Function),"SQL Server PIVOT completion leaked into PostgreSQL");
      expect(complete(ora,"SELECT * FROM sales UNPIVOT INC|"),"INCLUDE NULLS",CompletionKind::Keyword);
      expect(complete(ora,"SELECT * FROM sales UNPIVOT EXCLUDE NU|"),"NULLS",CompletionKind::Keyword);
      expect(complete(ora,"SELECT * FROM sales UNPIVOT INCLUDE NULLS (total FO|"),"FOR",CompletionKind::Keyword);
      expect(complete(ms,"SELECT * FROM sales s UNPIVOT (total FOR quarter I|"),"IN",CompletionKind::Keyword);
      const auto oracle=complete(ora,"SELECT u.qu| FROM (SELECT 1 id,2 q1,3 q2 FROM SYS.DUAL) "
                                    "UNPIVOT (total FOR quarter IN (q1,q2)) u");
      expect(oracle,"QUARTER",CompletionKind::Column);
      const auto server=complete(ms,"SELECT u.| FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                    "UNPIVOT (total FOR quarter IN (q1,q2)) AS u");
      expect(server,"total",CompletionKind::Column);
      expect(server,"id",CompletionKind::Column);
      check(!find(server,"q1",CompletionKind::Column),"UNPIVOT output suggested a consumed input column");
      const auto input=complete(ora,"SELECT * FROM (SELECT 1 id,2 q1,3 q2 FROM SYS.DUAL) "
                                   "UNPIVOT INCLUDE NULLS (total FOR quarter IN (q1 AS 'first', q|");
      expect(input,"Q2",CompletionKind::Column);
      check(!find(input,"Q1",CompletionKind::Column) && !find(input,"QUARTER",CompletionKind::Column),
            "Oracle UNPIVOT input suggested a used column or an output descriptor");
      const auto middle=complete(ms,"SELECT * FROM (VALUES (1,2,3)) s([Item ID],q1,q2) "
                                    "UNPIVOT (total FOR quarter IN ([It|],q2)) u");
      expect(middle,"Item ID",CompletionKind::Column);
      const auto incomplete=complete(ms,"SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                        "UNPIVOT (total FOR quarter IN (q|;");
      expect(incomplete,"q2",CompletionKind::Column);
      const auto all=complete(ms,"SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                 "UNPIVOT (total FOR quarter IN (|,q2)) u");
      expect(all,"q1",CompletionKind::Column);
      check(!find(all,"q2",CompletionKind::Column) && !find(all,"total",CompletionKind::Column),
            "UNPIVOT input suggested a later column or an output measure");
      expect(complete(ora,"SELECT * FROM sales UNPIVOT ((total,units) FO|"),"FOR",CompletionKind::Keyword);
      expect(complete(ora,"SELECT * FROM sales UNPIVOT ((total,units) FOR (quarter,year_no) I|"),"IN",CompletionKind::Keyword);
      const std::string multi="SELECT * FROM (SELECT 1 id,2 q1,3 q2,4 v1,5 v2 FROM SYS.DUAL) "
                              "UNPIVOT ((total,units) FOR (quarter,year_no) IN ";
      expect(complete(ora,multi+"((q1,v1) AS ('first',2026),(q2,v|"),"V2",CompletionKind::Column);
      const auto reuse=complete(ora,multi+"((q1,v1) AS ('first',2026),(q2,|) AS ('second',2027))) u");
      expect(reuse,"V1",CompletionKind::Column);
      check(!find(reuse,"Q2",CompletionKind::Column),"UNPIVOT tuple suggested an already listed field");
      expect(complete(ora,"SELECT u.ye| FROM (SELECT 1 q1,2 v1 FROM SYS.DUAL) "
                          "UNPIVOT ((total,units) FOR (quarter,year_no) IN ((q1,v1) AS ('first',2026))) u"),
             "YEAR_NO",CompletionKind::Column);
      check(!find(complete(Dialect::PostgreSQL,"SELECT * FROM sales UNPIVOT INC|"),
                  "INCLUDE NULLS",CompletionKind::Keyword),"Oracle UNPIVOT completion leaked into PostgreSQL");
      CompletionOptions calcite;
      calcite.language.calciteExtensions=true;
      const std::string inputList="SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                                  "UNPIVOT INCLUDE NULLS (total FOR label IN (q1 AS 'used', q";
      expect(completeSql(Dialect::PostgreSQL,inputList,inputList.size(),nullptr,{},calcite),"q2",CompletionKind::Column);
      const std::string mode="SELECT * FROM sales UNPIVOT EXC";
      expect(completeSql(Dialect::PostgreSQL,mode,mode.size(),nullptr,{},calcite),"EXCLUDE NULLS",CompletionKind::Keyword);
      const std::string tuple="SELECT * FROM (VALUES (1,2,3,4,5)) s(id,q1,v1,q2,v2) "
          "UNPIVOT ((total,units) FOR (label,period) IN ((q1,v1),(q2,q";
      const auto tupleFields=completeSql(Dialect::PostgreSQL,tuple,tuple.size(),nullptr,{},calcite);
      expect(tupleFields,"q1",CompletionKind::Column);
      check(!find(tupleFields,"q2",CompletionKind::Column),"Calcite UNPIVOT suggested a duplicate within one tuple");
      const std::string pivot="SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) PIVOT ";
      const auto completePivot=[&](std::string text) {
        return completeSql(Dialect::PostgreSQL,text,text.size(),nullptr,{},calcite);
      };
      expect(completePivot(pivot+"(co"),"COUNT",CompletionKind::Function);
      expect(completePivot(pivot+"(MIN(q"),"q1",CompletionKind::Column);
      expect(completePivot(pivot+"(COUNT(*) AS n FO"),"FOR",CompletionKind::Keyword);
      expect(completePivot(pivot+"(COUNT(*) FOR q"),"q2",CompletionKind::Column);
      expect(completePivot(pivot+"(MIN(q1) FOR (q"),"q2",CompletionKind::Column);
      expect(completePivot(pivot+"(MIN(q1) FOR (q2) I"),"IN",CompletionKind::Keyword);
      const auto composite=completePivot(pivot+"(MIN(q1) FOR (q1,q");
      expect(composite,"q2",CompletionKind::Column);
      check(!find(composite,"q1",CompletionKind::Column),"Calcite PIVOT suggested a repeated axis");
      expect(completePivot(pivot+"(MIN(q1) FOR (id,q2) I"),"IN",CompletionKind::Keyword);
    }
    {
      const auto catalog=fixture();
      const auto pg=Dialect::PostgreSQL;
      const auto suggested=complete(pg,"SELECT mo| FROM users",&catalog);
      expect(suggested,"MODE",CompletionKind::Function);
      const auto *mode=find(suggested,"MODE",CompletionKind::Function);
      check(mode->insertText=="mode() WITHIN GROUP (ORDER BY )" && mode->cursor+1==mode->insertText.size(),
            "MODE completion did not place the cursor in the ordering clause");
      expect(complete(pg,"SELECT pg_catalog.mo| FROM users",&catalog),"MODE",CompletionKind::Function);
      expect(complete(pg,"SELECT MODE() WI|"),"WITHIN GROUP",CompletionKind::Keyword);
      expect(complete(pg,"SELECT MODE() WITHIN G|"),"GROUP",CompletionKind::Keyword);
      expect(complete(pg,"SELECT MODE() WITHIN GROUP (ORD|"),"ORDER BY",CompletionKind::Keyword);
      expect(complete(pg,"SELECT MODE() WITHIN GROUP (ORDER B|"),"BY",CompletionKind::Keyword);
      const auto incomplete=complete(pg,"SELECT MODE() WITHIN GROUP (ORDER BY u.na| FROM public.users u",&catalog);
      expect(incomplete,"name",CompletionKind::Column);
      check(incomplete.parsedScope,"unterminated WITHIN GROUP lost its parsed table scope");
      const auto fraction=complete(pg,"SELECT percentile_di| FROM users",&catalog);
      expect(fraction,"PERCENTILE_DISC",CompletionKind::Function);
      const auto *percentile=find(fraction,"PERCENTILE_DISC",CompletionKind::Function);
      check(percentile->selection==3 && percentile->insertText.substr(percentile->cursor,3)=="0.5" &&
            percentile->insertText.find("WITHIN GROUP (ORDER BY )")!=std::string::npos,
            "percentile suggestion did not select the editable fraction");
      expect(complete(pg,"SELECT percentile_cont((0.5)) WI|"),"WITHIN GROUP",CompletionKind::Keyword);
    }
    {
      MemoryCatalog mysqlCatalog;
      mysqlCatalog.tables.push_back({"app","app","source_row",
                                    {{"account_id",ValueType::Integer},{"display_name",ValueType::String}}});
      mysqlCatalog.tables.push_back({"app","app","audit_row",{{"audit_text",ValueType::String}}});
      for (const auto dialect:{Dialect::MySQL,Dialect::MariaDB}) {
        const std::string header="CREATE TRIGGER audit_row_trg ";
        const auto prefix=header+"BEFORE UPDATE ON app.source_row FOR EACH ROW ";
        expect(complete(dialect,prefix+"SET NEW.dis|",&mysqlCatalog),"display_name",CompletionKind::Column);
        const auto read=complete(dialect,prefix+"SET NEW.display_name = OLD.di|",&mysqlCatalog);
        expect(read,"display_name",CompletionKind::Column);
        check(!find(read,"audit_text",CompletionKind::Column),"trigger candidate leaked a column from a different table");
        check(!find(complete(dialect,header+"BEFORE INSERT ON source_row FOR EACH ROW SET @v = OLD.di|",&mysqlCatalog),
                    "display_name",CompletionKind::Column),"INSERT trigger exposed OLD");
        check(!find(complete(dialect,header+"AFTER DELETE ON source_row FOR EACH ROW SET @v = NEW.di|",&mysqlCatalog),
                    "display_name",CompletionKind::Column),"DELETE trigger exposed NEW");
        check(!find(complete(dialect,header+"AFTER UPDATE ON source_row FOR EACH ROW SET NEW.di|",&mysqlCatalog),
                    "display_name",CompletionKind::Column),"AFTER trigger offered an UPDATE to NEW");
        expect(complete(dialect,header+"AFTER UPDATE ON source_row FOR EACH ROW SET @v = NEW.di|",&mysqlCatalog),
               "display_name",CompletionKind::Column);
        expect(complete(dialect,"DELIMITER $$\n"+prefix+
                        "BEGIN SET @v = CASE WHEN OLD.account_id=0 THEN 1 ELSE 2 END; SET NEW.display_|",
                        &mysqlCatalog),"display_name",CompletionKind::Column);
        check(!find(complete(dialect,prefix+"BEGIN SET @v = OLD.display_name; END; SELECT NEW.di|",
                            &mysqlCatalog),"display_name",CompletionKind::Column),"trigger scope escaped END");
      }
      expect(complete(Dialect::MySQL,"CREATE TABLE source_row (id INT, text_name VARCHAR(20)); "
                      "CREATE DEFINER=CURRENT_USER TRIGGER tr BEFORE UPDATE ON source_row FOR EACH ROW SET NEW.te|"),
             "text_name",CompletionKind::Column);
      MemoryCatalog sqliteCatalog;
      sqliteCatalog.tables.push_back({"main","main","source_row",{{"display_name",ValueType::String}}});
      const auto sqliteCompletion=[&](std::string sql) {
        const auto cursor=sql.find('|');
        sql.erase(cursor,1);
        return completeSql(Dialect::SQLite,std::move(sql),cursor,&sqliteCatalog,{"main","main",Dialect::SQLite});
      };
      expect(sqliteCompletion("CREATE TRIGGER tr AFTER UPDATE ON source_row WHEN NEW.di|"),
             "display_name",CompletionKind::Column);
      expect(sqliteCompletion("CREATE TRIGGER tr AFTER UPDATE ON main.source_row "
                              "BEGIN SELECT 'NOT END'; SELECT OLD.di|; END;"),
             "display_name",CompletionKind::Column);
      check(!find(sqliteCompletion("CREATE TRIGGER tr AFTER INSERT ON source_row BEGIN SELECT OLD.di|"),
                  "display_name",CompletionKind::Column),"SQLite INSERT trigger exposed OLD");
    }
    {
      const auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      const auto alterations=complete(pg,"ALTER TABLE public.users |",&catalog);
      expect(alterations,"ALTER COLUMN",CompletionKind::Keyword);
      expect(alterations,"RENAME COLUMN",CompletionKind::Keyword);
      check(!find(alterations,"orders",CompletionKind::Table),"ALTER action suggested another table");
      const auto dropColumn=complete(pg,"ALTER TABLE IF EXISTS public.users DROP COLUMN IF EXISTS |",&catalog);
      expect(dropColumn,"name",CompletionKind::Column);
      check(!find(dropColumn,"amount",CompletionKind::Column),"ALTER column escaped the target table");
      expect(complete(pg,"ALTER TABLE public.users DROP COLUMN IF EX|",&catalog),"EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE I|",&catalog),"IF EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ADD COLUMN I|",&catalog),"IF NOT EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ADD IF N|",&catalog),"NOT EXISTS",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ADD IF NOT E|",&catalog),"EXISTS",CompletionKind::Keyword);
      check(!find(complete(pg,"ALTER TABLE public.users ADD IF NOT EXISTS |",&catalog),
                  "id",CompletionKind::Column),"guarded declaration suggested an existing column");
      expect(complete(pg,"ALTER TABLE public.users ADD IF NOT EXISTS note TE|",&catalog),"TEXT",CompletionKind::Type);
      expect(complete(pg,"ALTER TABLE public.users ALTER name SET D|",&catalog),"DATA TYPE",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ALTER name SET DATA T|",&catalog),"TYPE",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ALTER name SET DATA TYPE TE|",&catalog),"TEXT",CompletionKind::Type);
      expect(complete(pg,"ALTER TABLE public.users RENAME na|",&catalog),"name",CompletionKind::Column);
      expect(complete(pg,"ALTER TABLE public.users RENAME name T|",&catalog),"TO",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users ALTER COLUMN name SET N|",&catalog),"NOT NULL",CompletionKind::Keyword);
      expect(complete(pg,"ALTER TABLE public.users RENAME COLUMN name T|",&catalog),"TO",CompletionKind::Keyword);
      check(!find(complete(pg,"ALTER TABLE public.users RENAME COLUMN name TO |",&catalog),
                  "id",CompletionKind::Column),"rename destination suggested an existing column");
      check(!find(complete(pg,"ALTER TABLE public.users ADD COLUMN |",&catalog),
                  "id",CompletionKind::Column),"new column suggested an existing column");
      expect(complete(pg,"ALTER TABLE public.users ADD COLUMN note TE|",&catalog),"TEXT",CompletionKind::Type);
      const auto subsequent=complete(pg,"ALTER TABLE public.users ADD COLUMN note TEXT, DROP COLUMN name, "
                                        "ALTER COLUMN |",&catalog);
      expect(subsequent,"note",CompletionKind::Column);
      check(!find(subsequent,"name",CompletionKind::Column),"a column dropped earlier in ALTER remained visible");
      const auto guardedChanges=complete(pg,"ALTER TABLE public.users ADD IF NOT EXISTS note TEXT, "
                                           "DROP IF EXISTS name, ALTER COLUMN |",&catalog);
      expect(guardedChanges,"note",CompletionKind::Column);
      check(!find(guardedChanges,"name",CompletionKind::Column),"a guarded drop did not update the statement scope");
      const auto my=Dialect::MySQL;
      for (const auto dialect:{Dialect::MariaDB,Dialect::TiDB}) {
        expect(complete(dialect,"ALTER TABLE app.users ADD COLUMN I|",&catalog),"IF NOT EXISTS",CompletionKind::Keyword);
        expect(complete(dialect,"ALTER TABLE app.users DROP IF EX|",&catalog),"EXISTS",CompletionKind::Keyword);
      }
      expect(complete(Dialect::MariaDB,"ALTER TABLE IF E|",&catalog),"EXISTS",CompletionKind::Keyword);
      check(!find(complete(my,"ALTER TABLE app.users ADD COLUMN I|",&catalog),"IF NOT EXISTS",CompletionKind::Keyword),
            "MySQL offered a MariaDB column guard");
      expect(complete(my,"ALTER TABLE app.users CHANGE COLUMN na|",&catalog),"name",CompletionKind::Column);
      expect(complete(my,"ALTER TABLE app.users MODIFY na| VARCHAR(20)",&catalog),"name",CompletionKind::Column);
      const auto ms=Dialect::SQLServer;
      const auto reservedSchema=complete(ms,"SELECT * FROM pu|",&catalog);
      expect(reservedSchema,"public",CompletionKind::Schema);
      check(find(reservedSchema,"public",CompletionKind::Schema)->insertText=="[public].",
            "SQL Server reserved schema completion was not delimited");
      auto reservedCatalog=catalog;
      reservedCatalog.tables.front().columns.push_back({"fillfactor",ValueType::Integer});
      const auto reservedColumn=complete(ms,"SELECT fi| FROM [public].users",&reservedCatalog);
      expect(reservedColumn,"fillfactor",CompletionKind::Column);
      check(find(reservedColumn,"fillfactor",CompletionKind::Column)->insertText=="[fillfactor]",
            "SQL Server reserved column completion was not delimited");
      const auto sessionValue=complete(ms,"SELECT CURRENT_U|");
      expect(sessionValue,"CURRENT_USER",CompletionKind::Function);
      check(find(sessionValue,"CURRENT_USER",CompletionKind::Function)->insertText=="CURRENT_USER",
            "SQL Server value keyword completion added invalid parentheses");
      const auto keywordCall=complete(ms,"SELECT COAL|");
      expect(keywordCall,"COALESCE",CompletionKind::Function);
      check(find(keywordCall,"COALESCE",CompletionKind::Function)->insertText=="COALESCE()",
            "SQL Server builtin function completion was quoted as an identifier");
      expect(complete(ms,"ALTER TABLE app.[public].users ALTER COLUMN na|",&catalog),"name",CompletionKind::Column);
      expect(complete(ms,"ALTER TABLE app.[public].users ALTER COLUMN name NV|",&catalog),"NVARCHAR",CompletionKind::Type);
      const auto output=complete(ms,"INSERT INTO [public].users(id) OUTPUT ins|",&catalog);
      expect(output,"inserted",CompletionKind::Alias);
      check(find(output,"inserted",CompletionKind::Alias)->insertText=="inserted.",
            "OUTPUT row alias did not enter the member slot");
      expect(complete(ms,"INSERT INTO [public].users(id) OUTPUT INSERTED.na| VALUES(1)",&catalog),
             "name",CompletionKind::Column);
      expect(complete(ms,"INSERT INTO [public].users(id) OUTPUT inserted.[Dis|]",&catalog),
             "DisplayName",CompletionKind::Column);
      check(!find(complete(ms,"INSERT INTO [public].users(id) OUTPUT deleted.na| VALUES(1)",&catalog),
                  "name",CompletionKind::Column),"INSERT OUTPUT exposed DELETED");
      const auto qualifiedOutput=complete(ms,"DELETE FROM [public].users OUTPUT na|",&catalog);
      expect(qualifiedOutput,"deleted.name",CompletionKind::Column);
      check(!find(qualifiedOutput,"name",CompletionKind::Column),"DELETE OUTPUT suggested a bare target column");
      expect(complete(ms,"DELETE FROM [public].users OUTPUT deleted.na| WHERE id=1",&catalog),
             "name",CompletionKind::Column);
      check(!find(complete(ms,"DELETE FROM [public].users OUTPUT inserted.na| WHERE id=1",&catalog),
                  "name",CompletionKind::Column),"DELETE OUTPUT exposed INSERTED");
      const std::string outputTail=" FROM [public].users u JOIN [public].orders o ON o.user_id=u.id";
      expect(complete(ms,"UPDATE u SET u.name='edited' OUTPUT inserted.na|"+outputTail,&catalog),
             "name",CompletionKind::Column);
      expect(complete(ms,"UPDATE u SET u.name='edited' OUTPUT o.am|"+outputTail,&catalog),
             "amount",CompletionKind::Column);
      check(!find(complete(ms,"UPDATE u SET u.name='edited' OUTPUT u.na|"+outputTail,&catalog),
                  "name",CompletionKind::Column),"UPDATE OUTPUT exposed target alias directly");
      check(!find(complete(ms,"UPDATE [public].users SET name='edited' OUTPUT inserted.name "
                             "WHERE inserted.na|='edited'",&catalog),
                  "name",CompletionKind::Column),"OUTPUT pseudo-row escaped into WHERE");
      expect(complete(ms,"CREATE TABLE scratch (own_value INT); INSERT INTO scratch OUTPUT inserted.own|"),
             "own_value",CompletionKind::Column);
      auto auditCatalog=catalog;
      auditCatalog.tables.push_back({"app","public","audit_log",{{"item_id",ValueType::Integer},
          {"old_name",ValueType::String},{"new_name",ValueType::String}},true,true});
      const auto stored=std::string("UPDATE [public].users SET name='edited' OUTPUT deleted.name,inserted.name INTO ");
      expect(complete(ms,stored+"[public].aud|",&auditCatalog),"audit_log",CompletionKind::Table);
      expect(complete(ms,stored+"[public].audit_log (old_|)",&auditCatalog),"old_name",CompletionKind::Column);
      const auto sinkColumns=complete(ms,stored+"[public].audit_log (item_id, |, new_name)",&auditCatalog);
      expect(sinkColumns,"old_name",CompletionKind::Column);
      check(!find(sinkColumns,"item_id",CompletionKind::Column) && !find(sinkColumns,"new_name",CompletionKind::Column),
            "OUTPUT INTO repeated a target column already listed");
      expect(complete(ms,"INSERT INTO [public].users OUTPUT inserted.na| INTO [public].audit_log(old_name) VALUES(1)",&auditCatalog),
             "name",CompletionKind::Column);
      expect(complete(ms,stored+"[public].audit_log (old_name,new_name) OUTPUT inserted.na|",&auditCatalog),
             "name",CompletionKind::Column);
      expect(complete(ms,"CREATE TABLE #audit (old_name VARCHAR(20)); "
                         "DELETE FROM [public].users OUTPUT deleted.name INTO #audit (old_|",&auditCatalog),
             "old_name",CompletionKind::Column);
      const std::string merge="MERGE INTO [public].users u USING [public].orders o ON u.id=o.user_id "
                              "WHEN MATCHED THEN UPDATE SET u.name='updated' "
                              "WHEN NOT MATCHED THEN INSERT (id,name) VALUES (o.id,'new') OUTPUT ";
      const auto action=complete(ms,merge+"$ac|",&auditCatalog);
      expect(action,"$action",CompletionKind::Column);
      check(find(action,"$action",CompletionKind::Column)->replacement.begin==merge.size(),
            "MERGE completion did not replace the partial dollar-prefixed value");
      expect(complete(ms,merge+"inserted.na|",&auditCatalog),"name",CompletionKind::Column);
      expect(complete(ms,merge+"deleted.na|;",&auditCatalog),"name",CompletionKind::Column);
      expect(complete(ms,merge+"o.am|;",&auditCatalog),"amount",CompletionKind::Column);
      expect(complete(ms,merge+"deleted.name INTO [public].audit_log(old_|",&auditCatalog),
             "old_name",CompletionKind::Column);
      check(!find(complete(ms,"INSERT INTO [public].users OUTPUT $ac|",&auditCatalog),
                  "$action",CompletionKind::Column),"MERGE pseudo-column was suggested in INSERT");
      const auto ora=Dialect::Oracle;
      MemoryCatalog oracleCatalog;
      oracleCatalog.tables.push_back({"app","PUBLIC","USERS",{{"ID",ValueType::Integer},{"NAME",ValueType::String}}});
      expect(complete(ora,"ALTER TABLE public.users MODIFY (name VARCHAR2(20), id|",&oracleCatalog),"ID",CompletionKind::Column);
      expect(complete(pg,"CREATE TABLE scratch (nickname TEXT); ALTER TABLE scratch DROP COLUMN ni|"),
             "nickname",CompletionKind::Column);
      const auto primary=complete(pg,"CREATE TABLE scratch (ticket_id int, site_id int, "
                                     "PRIMARY KEY (ticket_id, |",&catalog);
      expect(primary,"site_id",CompletionKind::Column);
      check(!find(primary,"ticket_id",CompletionKind::Column) && !find(primary,"amount",CompletionKind::Column),
            "PRIMARY KEY suggestions repeated a field or used an unrelated table");
      const auto foreign=complete(pg,"CREATE TABLE scratch (child_id int, owner_id int, "
                                     "CONSTRAINT fk FOREIGN KEY (o|) REFERENCES public.users(id))",&catalog);
      expect(foreign,"owner_id",CompletionKind::Column);
      const auto unique=complete(pg,"CREATE TABLE scratch (alpha int, beta int, gamma int, "
                                    "UNIQUE (alpha, |, gamma))");
      expect(unique,"beta",CompletionKind::Column);
      check(!find(unique,"gamma",CompletionKind::Column),"UNIQUE completion repeated a later field");
      expect(complete(my,"CREATE TEMPORARY TABLE app.scratch (item_id INT, unit_cost DECIMAL(10,2), "
                         "PRIMARY KEY (itemid|"),"item_id",CompletionKind::Column);
      expect(complete(ms,"CREATE TABLE dbo.scratch ([Item ID] INT, CONSTRAINT pk PRIMARY KEY ([It|"),
             "Item ID",CompletionKind::Column);
      expect(complete(ora,"CREATE TABLE scratch (local_code NUMBER(10), CONSTRAINT uq UNIQUE (LOCAL_|"),
             "LOCAL_CODE",CompletionKind::Column);
      expect(complete(Dialect::SQLite,"CREATE TABLE scratch (local_code INTEGER, UNIQUE (loc|"),
             "local_code",CompletionKind::Column);
      for (const auto dialect:{pg,my,ms,ora,Dialect::SQLite}) {
        const auto constraint=complete(dialect,"CREATE TABLE scratch (minimum_count INTEGER, max_count INTEGER, "
                                               "CONSTRAINT bounds CHECK ((minimum_count <= maxc|",&catalog);
        expect(constraint,dialect==ora?"MAX_COUNT":"max_count",CompletionKind::Column);
        if (dialect!=ora)
          check(!find(constraint,"amount",CompletionKind::Column),"CHECK completion leaked an unrelated table field");
      }
      expect(complete(pg,"ALTER TABLE public.orders ADD CONSTRAINT nonnegative CHECK (am|",&catalog),
             "amount",CompletionKind::Column);
      expect(complete(pg,"CREATE TABLE scratch (pay NUMERIC, fee NUMERIC CHECK (pa|"),
             "pay",CompletionKind::Column);
      auto insert = complete(pg, "INSERT INTO public.users (id, |) VALUES (1, 'name');", &catalog);
      expect(insert, "name", CompletionKind::Column);
      check(!find(insert, "id", CompletionKind::Column), "INSERT repeated a target column");
      check(std::all_of(insert.items.begin(), insert.items.end(), [](const auto &item) {
        return item.kind == CompletionKind::Column;
      }), "INSERT target list contains expression candidates");
      auto conflict=complete(pg,"INSERT INTO public.users AS u(id) SELECT user_id FROM orders "
                                "ON CONFLICT (id, na|",&catalog);
      expect(conflict,"name",CompletionKind::Column);
      check(!find(conflict,"user_id",CompletionKind::Column),"conflict inference offered source query columns");
      const auto middle=complete(pg,"INSERT INTO public.users(id) VALUES (1) "
                                    "ON CONFLICT (id, |, \"DisplayName\") DO NOTHING",&catalog);
      expect(middle,"name",CompletionKind::Column);
      check(middle.items.size()==1,"conflict inference repeated a column left or right of the cursor");
      expect(complete(pg,"CREATE TABLE scratch (account_id INT, nickname TEXT); "
                         "INSERT INTO scratch DEFAULT VALUES ON CONFLICT (ni|"),"nickname",CompletionKind::Column);
      MemoryCatalog sqliteCatalog;
      auto sqliteTable=catalog.tables.front();
      sqliteTable.database=sqliteTable.schema="main";
      sqliteCatalog.tables.push_back(std::move(sqliteTable));
      const std::string sqliteInsert="INSERT INTO main.users(id) VALUES(1) ON CONFLICT (na";
      expect(completeSql(Dialect::SQLite,sqliteInsert,sqliteInsert.size(),&sqliteCatalog,
                         {"main","main",Dialect::SQLite}),"name",CompletionKind::Column);
      const std::string upsert="INSERT INTO public.users AS u(id) SELECT user_id FROM orders "
                               "ON CONFLICT (id) DO UPDATE SET ";
      const auto assignments=complete(pg,upsert+"id=excluded.id, |",&catalog);
      expect(assignments,"name",CompletionKind::Column);
      check(!find(assignments,"id",CompletionKind::Column) && !find(assignments,"user_id",CompletionKind::Column),
            "upsert assignment candidates include an assigned or source column");
      const auto assignmentMiddle=complete(pg,upsert+"|=excluded.name, \"DisplayName\"='x'",&catalog);
      expect(assignmentMiddle,"name",CompletionKind::Column);
      check(!find(assignmentMiddle,"DisplayName",CompletionKind::Column),"upsert repeated a later assignment");
      expect(complete(pg,upsert+"name=excluded.na|",&catalog),"name",CompletionKind::Column);
      const auto mysql=Dialect::MySQL;
      expect(complete(mysql,"INSERT INTO app.users (id) VALUES (1) ON DUPLICATE KEY UPDATE users.na|",
                      &catalog),"name",CompletionKind::Column);
      const std::string sqliteAssignment=sqliteInsert.substr(0,sqliteInsert.size()-2)+
                                         "id) DO UPDATE SET na";
      expect(completeSql(Dialect::SQLite,sqliteAssignment,sqliteAssignment.size(),&sqliteCatalog,
                         {"main","main",Dialect::SQLite}),"name",CompletionKind::Column);
      auto update = complete(pg, "UPDATE public.users u SET id=COALESCE(1,2), n|= 'name' FROM orders;", &catalog);
      expect(update, "name", CompletionKind::Column);
      check(!find(update,"amount",CompletionKind::Column), "UPDATE SET column came from FROM");
      auto updateContext = complete(pg, "WITH src AS (SELECT 1 AS n) UPDATE public.users SET |", &catalog);
      expect(updateContext,"name",CompletionKind::Column);
      auto tsqlTarget = complete(Dialect::SQLServer,
          "UPDATE u SET n| = '' FROM [public].users AS u JOIN [public].orders AS o ON u.id=o.id;", &catalog);
      expect(tsqlTarget, "name", CompletionKind::Column);
      check(!find(tsqlTarget, "amount", CompletionKind::Column), "UPDATE alias resolved to the wrong side");
      auto insertMiddle = complete(pg, R"(INSERT INTO public.users (id, |, "DisplayName") VALUES (1, 'n', 'd');)", &catalog);
      expect(insertMiddle, "name", CompletionKind::Column);
      check(insertMiddle.items.size() == 1, "INSERT repeated a target column after the cursor");
      expect(complete(pg, "SELECT public.users.n| FROM public.users;", &catalog), "name", CompletionKind::Column);
      check(!find(complete(pg, "SELECT other.u.n| FROM public.users AS u;", &catalog), "name", CompletionKind::Column),
            "a partially matching qualifier leaked columns");
      check(!find(complete(pg, "SELECT public.users.n| FROM public.users AS u;", &catalog), "name", CompletionKind::Column),
            "an alias did not hide the physical relation name");
      auto literal = complete(pg, "UPDATE public.users SET id=COAL|;", &catalog);
      expect(literal, "COALESCE", CompletionKind::Function);
      auto quote = complete(pg, R"(INSERT INTO public.users ("Disp|") VALUES ('name');)", &catalog);
      const auto *column = find(quote,"DisplayName",CompletionKind::Column);
      check(column && column->insertText=="\"DisplayName\"", "quoted target column lost original spelling");
      check(!find(complete(pg,"INSERT INTO missing (|)",&catalog),"name",CompletionKind::Column),
            "unknown target borrowed unrelated column names");
    }
    {
      auto catalog = fixture();
      for (auto &table : catalog.tables)
        if (table.name == "orders") table.columns.push_back({"name", ValueType::String});
      const auto pg = Dialect::PostgreSQL;
      auto joined = complete(pg, "SELECT * FROM users u JOIN orders o USING (|", &catalog);
      expect(joined, "id", CompletionKind::Column);
      expect(joined, "name", CompletionKind::Column);
      check(joined.items.size() == 2, "USING suggested a non-common column or another kind");
      auto used = complete(pg, "SELECT * FROM users u JOIN orders o USING (id, |);", &catalog);
      expect(used, "name", CompletionKind::Column);
      check(used.items.size() == 1, "USING suggested an already used column");
      auto cte = complete(pg, "WITH x(pk) AS (SELECT id FROM users) "
                             "SELECT * FROM x JOIN (SELECT id AS pk FROM orders) y USING (p|);", &catalog);
      expect(cte, "pk", CompletionKind::Column);
      auto merged = complete(pg, "SELECT * FROM users u JOIN orders o USING(id) "
                              "JOIN users x USING (i|);", &catalog);
      expect(merged, "id", CompletionKind::Column);
      auto ambiguous = complete(pg, "SELECT * FROM users u JOIN orders o ON u.id=o.id "
                                 "JOIN users x USING (i|);", &catalog);
      check(!find(ambiguous, "id", CompletionKind::Column), "USING suggested an ambiguous name");
      auto missing = complete(pg, "SELECT * FROM users u JOIN unknown x USING (|);", &catalog);
      check(missing.items.empty(), "USING guessed a column from a missing table");
      auto mysql = complete(Dialect::MySQL, "SELECT * FROM users JOIN orders USING (|)", &catalog);
      expect(mysql, "id", CompletionKind::Column);
    }
    {
      const auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      auto order = complete(pg, "SELECT COUNT(*) AS total, id FROM users GROUP BY id ORDER BY to| DESC;", &catalog);
      expect(order, "total", CompletionKind::Column);
      auto group = complete(pg, "SELECT id AS person_id, COUNT(*) AS rows_n FROM users GROUP BY per|;", &catalog);
      expect(group, "person_id", CompletionKind::Column);
      check(!find(complete(pg, "SELECT COUNT(*) AS rows_n FROM users GROUP BY rows|;", &catalog),
                  "rows_n", CompletionKind::Column), "GROUP BY suggested an aggregate output");
      check(!find(complete(pg, "SELECT id AS person_id FROM users WHERE per|;", &catalog),
                  "person_id", CompletionKind::Column), "output alias leaked into WHERE");
      check(!find(complete(pg, "SELECT id AS n FROM users ORDER BY n| + 1;", &catalog),
                  "n", CompletionKind::Column), "bare PostgreSQL order alias leaked into a scalar expression");
      check(!find(complete(pg, "SELECT id AS shared, name AS shared FROM users ORDER BY sh|;", &catalog),
                  "shared", CompletionKind::Column), "an ambiguous output alias was suggested");
      auto set = complete(pg, "SELECT id AS person_id FROM users UNION ALL "
                             "SELECT user_id AS wrong_name FROM orders ORDER BY |;", &catalog);
      check(set.items.size() == 1, "compound ORDER BY suggested non-output names");
      expect(set, "person_id", CompletionKind::Column);
      const auto grouped = complete(Dialect::MySQL,
          "(SELECT id AS person_id FROM users ORDER BY name LIMIT 3) ORDER BY | LIMIT 1;", &catalog);
      expect(grouped, "person_id", CompletionKind::Column);
      check(!find(grouped, "name", CompletionKind::Column),
            "inner source column leaked into the parenthesized query's outer order");
      expect(complete(Dialect::SQLServer, "SELECT id AS person_id FROM users ORDER BY per|;", &catalog),
             "person_id", CompletionKind::Column);
      check(!find(complete(Dialect::SQLServer, "SELECT id AS person_id FROM users GROUP BY per|;", &catalog),
                  "person_id", CompletionKind::Column), "SQL Server GROUP BY suggested a SELECT alias");
    }
    {
      const auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      auto inJoin = complete(pg, "SELECT * FROM users u JOIN orders o ON o.us|=u.id "
                               "JOIN (SELECT 1 AS future_id) x ON TRUE;", &catalog);
      expect(inJoin, "user_id", CompletionKind::Column);
      auto future = complete(pg, "SELECT * FROM users u JOIN orders o ON | "
                               "JOIN (SELECT 1 AS future_id) x ON TRUE;", &catalog);
      check(!find(future,"future_id",CompletionKind::Column) && !find(future,"x",CompletionKind::Alias),
            "JOIN ON suggested a relation from a later join");
      auto comma = complete(pg, "SELECT * FROM users before_join, "
                              "orders o JOIN users u ON before_join.n|=u.name;", &catalog);
      check(!find(comma,"name",CompletionKind::Column),
            "JOIN ON suggested the left side of a separate comma join");
      auto later = complete(pg, "SELECT * FROM users u JOIN orders o ON o.user_id=u.id "
                              "JOIN (SELECT 1 AS future_id) x ON x.fut|=o.id;", &catalog);
      expect(later,"future_id",CompletionKind::Column);
    }
    {
      const auto my = Dialect::MySQL;
      expect(complete(my, "CREATE ALGO|"),"ALGORITHM",CompletionKind::Keyword);
      expect(complete(my, "CREATE ALGORITHM = TEM|"),"TEMPTABLE",CompletionKind::Keyword);
      expect(complete(my, "CREATE OR REPLACE ALGORITHM=MERGE DEF|"),"DEFINER",CompletionKind::Keyword);
      expect(complete(my, "CREATE ALGORITHM=MERGE DEFINER = CUR|"),"CURRENT_USER",CompletionKind::Keyword);
      expect(complete(my, "CREATE ALGORITHM=UNDEFINED DEFINER='reader'@'localhost' SQL SEC|"),
             "SECURITY",CompletionKind::Keyword);
      auto security = complete(my, "CREATE SQL SECURITY |");
      expect(security,"INVOKER",CompletionKind::Keyword);
      expect(security,"DEFINER",CompletionKind::Keyword);
      check(security.items.size() == 2, "view security mode suggested unrelated expressions");
      expect(complete(my, "CREATE DEFINER=CURRENT_USER() FUN|"),"FUNCTION",CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB, "CREATE SQL SECURITY INVOKER VI|"),"VIEW",CompletionKind::Keyword);
      check(!find(complete(Dialect::PostgreSQL,"CREATE ALGO|"),"ALGORITHM",CompletionKind::Keyword),
            "MySQL view header keyword leaked to PostgreSQL");
    }
    {
      auto catalog = fixture();
      catalog.tables.front().primaryKey = {"id"};
      catalog.tables.front().primaryKeyKnown = true;
      const auto pg = Dialect::PostgreSQL;
      auto reference = complete(pg, "CREATE TABLE people (owner_id int REFERENCES public.users(|", &catalog);
      expect(reference, "id", CompletionKind::Column);
      expect(reference, "name", CompletionKind::Column);
      check(reference.items.front().label == "id", "foreign-key completion did not prefer the primary key");
      check(!find(reference, "amount", CompletionKind::Column), "foreign-key completion used another table");
      auto more = complete(pg, "ALTER TABLE orders ADD FOREIGN KEY (user_id, amount) "
                             "REFERENCES public.users(id, n|);", &catalog);
      expect(more, "name", CompletionKind::Column);
      check(!find(more,"id",CompletionKind::Column), "foreign-key completion repeated a column");
      check(!find(complete(pg, "ALTER TABLE orders ADD FOREIGN KEY (user_id) REFERENCES public.unknown(|", &catalog),
                  "id", CompletionKind::Column), "foreign-key completion pulled from the altered table");
      expect(complete(Dialect::MySQL, "CREATE TABLE people (id int, "
                      "FOREIGN KEY (id) REFERENCES users(i|));", &catalog),"id",CompletionKind::Column);
    }
    {
      const auto my = Dialect::MySQL;
      expect(complete(my,"CREATE PROCEDURE I|"),"IF NOT EXISTS",CompletionKind::Keyword);
      expect(complete(my,"CREATE FUNCTION IF N|"),"NOT EXISTS",CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB,"CREATE PROCEDURE IF NOT E|"),"EXISTS",CompletionKind::Keyword);
      expect(complete(my,"CREATE PROCEDURE p() COM|"),"COMMENT",CompletionKind::Keyword);
      expect(complete(my,"CREATE PROCEDURE p() LANGUAGE S|"),"SQL",CompletionKind::Keyword);
      expect(complete(my,"CREATE FUNCTION f(x INT) RETURNS INT READS SQL D|"),"DATA",CompletionKind::Keyword);
      expect(complete(my,"CREATE FUNCTION f() RETURNS INT SQL SECURITY IN|"),"INVOKER",CompletionKind::Keyword);
      expect(complete(Dialect::MariaDB,"CREATE PROCEDURE p() COMMENT 'demo' BE|"),"BEGIN",CompletionKind::Keyword);
      check(complete(my,"CREATE PROCEDURE p() COMMENT 'de|mo' SELECT 1;").suppressed,
            "routine header completion interfered with a comment string");
    }
    {
      const auto tidb = Dialect::TiDB, oceanbase = Dialect::OceanBase;
      expect(complete(tidb, "CREATE TABLE t(id BIGINT A|)"), "AUTO_RANDOM", CompletionKind::Keyword);
      expect(complete(tidb, "CREATE TABLE t(id BIGINT,PRIMARY KEY(id) C|)"), "CLUSTERED", CompletionKind::Keyword);
      expect(complete(tidb, "CREATE TABLE t(id BIGINT) PRE|"), "PRE_SPLIT_REGIONS", CompletionKind::Keyword);
      expect(complete(tidb, "ALTER TABLE t PLACEMENT P|"), "POLICY", CompletionKind::Keyword);
      expect(complete(tidb, "ADMIN SHOW DDL J|"), "JOBS", CompletionKind::Keyword);
      expect(complete(tidb, "SELECT TIDB_VER|"), "TIDB_VERSION", CompletionKind::Function);
      const auto create = complete(tidb, "CREATE |");
      check(!find(create,"FUNCTION",CompletionKind::Snippet) &&
            !find(create,"TRIGGER",CompletionKind::Keyword), "TiDB offered unsupported stored objects");
      expect(complete(oceanbase, "CREATE TABLE t(id INT) TAB|"), "TABLEGROUP", CompletionKind::Keyword);
      const auto groupCompletion = [](Dialect dialect, LanguageOptions language, std::string text) {
        CompletionOptions options;
        options.language = std::move(language);
        return completeSql(dialect, text, text.size(), nullptr, {}, options);
      };
      LanguageOptions oracleMode;
      oracleMode.extension = SqlExtension::OceanBaseOracle;
      oracleMode.oceanBaseVersion = parseEngineVersion("4.2.0");
      expect(groupCompletion(Dialect::Oracle, oracleMode, "CREATE TABLEG"), "TABLEGROUP", CompletionKind::Keyword);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "ALTER TABLEGROUP order_group SH"), "SHARDING",
             CompletionKind::Keyword);
      auto oracleLegacy = oracleMode;
      oracleLegacy.oceanBaseVersion = parseEngineVersion("4.1.0");
      check(!find(groupCompletion(Dialect::Oracle, oracleLegacy, "ALTER TABLEGROUP order_group SH"),
                  "SHARDING", CompletionKind::Keyword), "old OceanBase offered an unavailable SHARDING clause");
      check(!find(groupCompletion(Dialect::Oracle, {}, "CREATE TABLEG"), "TABLEGROUP", CompletionKind::Keyword),
            "Oracle inherited the OceanBase-only TABLEGROUP keyword");
      const std::string declared = "CREATE TABLEGROUP billing_group SHARDING='NONE'; ";
      expect(groupCompletion(oceanbase, {}, declared + "DROP TABLEGROUP billing"),
             "billing_group", CompletionKind::TableGroup);
      expect(groupCompletion(oceanbase, {}, declared + "SHOW CREATE TABLEGROUP billing"),
             "billing_group", CompletionKind::TableGroup);
      expect(groupCompletion(oceanbase, {}, declared + "CREATE TABLE bills(id INT) TABLEGROUP=billing"),
             "billing_group", CompletionKind::TableGroup);
      expect(groupCompletion(Dialect::Oracle, oracleMode, declared + "ALTER TABLEGROUP billing"),
             "BILLING_GROUP", CompletionKind::TableGroup);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "ALTER TABLEGROUP billing_group A"),
             "ADD", CompletionKind::Keyword);
      const std::string billingTables = declared + "CREATE TABLE BILLING_INVOICES (id NUMBER); "
          "CREATE TABLE BILLING_PAYMENTS (id NUMBER); ";
      expect(groupCompletion(Dialect::Oracle, oracleMode, billingTables + "ALTER TABLEGROUP billing_group ADD BILLING_I"),
             "BILLING_INVOICES", CompletionKind::Table);
      expect(groupCompletion(Dialect::Oracle, oracleMode,
              billingTables + "ALTER TABLEGROUP billing_group ADD TABLE BILLING_INVOICES, BILLING_P"),
             "BILLING_PAYMENTS", CompletionKind::Table);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "CREATE TABLE invoices (id NUMBER) TABLEG"),
             "TABLEGROUP", CompletionKind::Keyword);
      expect(groupCompletion(Dialect::Oracle, oracleMode, billingTables + "ALTER TABLE billing_invoices SET TABLEGROUP = billing"),
             "BILLING_GROUP", CompletionKind::TableGroup);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "CREATE SEQUENCE billing_seq NOOR"),
             "NOORDER", CompletionKind::Keyword);
      expect(groupCompletion(Dialect::Oracle, oracleMode, "ALTER SEQUENCE billing_seq START WITH 9 RE"),
             "RESTART", CompletionKind::Keyword);
      check(!find(groupCompletion(Dialect::Oracle, oracleMode, "CREATE SEQUENCE billing_seq ORDER NOOR"),
                  "NOORDER", CompletionKind::Keyword), "a sequence with ORDER offered a conflicting NOORDER");
      check(!find(groupCompletion(oceanbase, {}, declared + "DROP TABLEGROUP billing_group; DROP TABLEGROUP billing"),
                  "billing_group", CompletionKind::TableGroup), "dropped group leaked into completion");
      expect(complete(oceanbase, "CREATE INDEX k ON t(id) LO|"), "LOCAL", CompletionKind::Keyword);
      expect(complete(oceanbase, "SHOW TABLEG|"), "TABLEGROUPS", CompletionKind::Keyword);
      check(!find(complete(Dialect::MySQL, "CREATE TABLE t(id INT) TAB|"),
                  "TABLEGROUP", CompletionKind::Keyword), "OceanBase tablegroup leaked to MySQL");
    }
    {
      CompletionOptions dameng;
      dameng.language.extension = SqlExtension::Dameng;
      const auto completeDm = [&](const std::string &sql) {
        return completeSql(Dialect::Oracle, sql, sql.size(), nullptr, {}, dameng);
      };
      expect(completeDm("CREATE PROCEDURE stock_total WITH ENC"), "ENCRYPTION", CompletionKind::Keyword);
      expect(completeDm("CREATE PROCEDURE stock_total WI"), "WITH ENCRYPTION", CompletionKind::Keyword);
      expect(completeDm("CREATE FUNCTION stock_total FO"), "FOR CALCULATE", CompletionKind::Keyword);
      expect(completeDm("CREATE FUNCTION stock_total WITH ENCRYPTION FOR CA"), "CALCULATE", CompletionKind::Keyword);
      expect(completeDm("CREATE PROCEDURE stock_total(p_amount IN INT) AS BEGIN p_am"),
             "P_AMOUNT", CompletionKind::Variable);
      const std::string table = "CREATE TABLE stock (id INT, amount INT); ";
      const std::string trigger = table + "CREATE TRIGGER stock_guard BEFORE UPDATE ON stock FOR EACH ROW ";
      expect(completeDm(table + "CREATE TRIGGER stock_guard BEFORE UPDATE ON stoc"),
             "STOCK", CompletionKind::Table);
      expect(completeDm(trigger + "BEGIN :NEW.am"), "AMOUNT", CompletionKind::Column);
      expect(completeDm(trigger + "BEGIN :NEW.amount := :OLD.am"), "AMOUNT", CompletionKind::Column);
      expect(completeDm(trigger + "WHEN (NEW.am"), "AMOUNT", CompletionKind::Column);
      const auto newRow = completeDm(trigger + "BEGIN :ne");
      const auto *alias = find(newRow, ":NEW", CompletionKind::Variable);
      check(alias && alias->insertText == ":NEW.", "Dameng trigger alias was missing or inserted as a quoted name");
      const auto colon = completeDm(trigger + "BEGIN :");
      expect(colon, ":NEW", CompletionKind::Variable);
      check(colon.replacement.begin == trigger.size() + std::string_view("BEGIN ").size() &&
                !find(colon, ":OLD", CompletionKind::Variable),
            "Dameng trigger alias completion did not replace the colon or exclude read-only rows");
      check(!find(completeDm(trigger + "BEGIN :OLD.am"), "AMOUNT", CompletionKind::Column),
            "Dameng completion offered a read-only trigger write target");
    }
    {
      const auto completeOracle = [](const std::string &text, int major) {
        CompletionOptions options;
        options.language.oracleMajor = major;
        return completeSql(Dialect::Oracle, text, text.size(), nullptr, {}, options);
      };
      expect(completeOracle("BEGIN FOR counter MU", 23), "MUTABLE", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 B", 23), "BY", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 BY 2 WHI", 23), "WHILE", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 BY 2 WHILE counter < 7 WHE", 23),
             "WHEN", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1..9 BY 2 WHILE cou", 23),
             "COUNTER", CompletionKind::Variable);
      expect(completeOracle("BEGIN FOR counter IN 1..3, counter+1..cou", 23),
             "COUNTER", CompletionKind::Variable);
      expect(completeOracle("BEGIN FOR counter IN 1, REP", 23), "REPEAT", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR counter IN 1, REPEAT cou", 23), "COUNTER", CompletionKind::Variable);
      expect(completeOracle("BEGIN FOR counter IN 1, REPEAT counter + 1 WHI", 23),
             "WHILE", CompletionKind::Keyword);
      check(!find(completeOracle("BEGIN FOR counter IN REP", 19), "REPEAT", CompletionKind::Keyword),
            "Oracle 19c offered a 21c iteration control");
      expect(completeOracle("BEGIN FOR n IN VAL", 23), "VALUES OF", CompletionKind::Keyword);
      expect(completeOracle("BEGIN FOR k, v IN PA", 23), "PAIRS OF", CompletionKind::Keyword);
      expect(completeOracle("DECLARE numbers SYS.ODCINUMBERLIST; BEGIN FOR n IN VALUES OF num", 23),
             "NUMBERS", CompletionKind::Variable);
      expect(completeOracle("DECLARE TYPE amounts_type IS VAR", 23), "VARRAY", CompletionKind::Keyword);
      expect(completeOracle("DECLARE TYPE amounts_type IS TABLE OF NUMBER; amounts amounts_ty", 23),
             "AMOUNTS_TYPE", CompletionKind::Type);
      expect(completeOracle("DECLARE TYPE amounts_type IS TABLE OF NUMBER; amounts amounts_type := amounts_ty", 23),
             "AMOUNTS_TYPE", CompletionKind::Function);
      const std::string arrays = "DECLARE TYPE amounts_type IS TABLE OF NUMBER INDEX BY VARCHAR2(10); "
          "amounts amounts_type; n NUMBER; BEGIN ";
      expect(completeOracle(arrays + "n := amounts.CO", 23), "COUNT", CompletionKind::Function);
      const auto exists = completeOracle(arrays + "IF amounts.EX", 23);
      expect(exists, "EXISTS", CompletionKind::Function);
      const auto *existsItem = find(exists, "EXISTS", CompletionKind::Function);
      check(existsItem && existsItem->insertText == "EXISTS()", "collection index completion omitted its argument slot");
      expect(completeOracle(arrays + "amounts.DEL", 23), "DELETE", CompletionKind::Procedure);
      check(!find(completeOracle(arrays + "amounts.TR", 23), "TRIM", CompletionKind::Procedure),
            "associative array offered TRIM");
      const std::string constant = "DECLARE nums CONSTANT SYS.ODCINUMBERLIST := SYS.ODCINUMBERLIST(1); n NUMBER; BEGIN ";
      expect(completeOracle(constant + "n := nums.LIM", 23), "LIMIT", CompletionKind::Function);
      check(!find(completeOracle(constant + "nums.EX", 23), "EXTEND", CompletionKind::Procedure),
            "read-only collection offered a mutating method");
      const std::string indexedType = "DECLARE TYPE lookup_type IS TABLE OF NUMBER INDEX BY VARCHAR2(10); "
          "first_key VARCHAR2(10) := 'id'; score NUMBER := 1; entries lookup_type := lookup_type(";
      expect(completeOracle(indexedType + "first_ke", 23), "FIRST_KEY", CompletionKind::Variable);
      expect(completeOracle(indexedType + "first_key ", 23), "=>", CompletionKind::Keyword);
      expect(completeOracle(indexedType + "first_key => sco", 23), "SCORE", CompletionKind::Variable);
      const std::string iterator = "DECLARE TYPE ids_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "ids ids_t; BEGIN ids := ids_t(FOR idx IN 1..5 ";
      expect(completeOracle(iterator + "B", 21), "BY", CompletionKind::Keyword);
      expect(completeOracle(iterator + "WHEN id", 21), "IDX", CompletionKind::Variable);
      expect(completeOracle(iterator + "INDEX -id", 21), "IDX", CompletionKind::Variable);
      expect(completeOracle(iterator + "SEQUENCE => id", 21), "IDX", CompletionKind::Variable);
      check(!find(completeOracle(iterator + "=> idx, 8 => id", 21), "IDX", CompletionKind::Variable),
            "Oracle associative iterand leaked into its sibling choice");
      check(!find(completeOracle(iterator + "=> id", 19), "IDX", CompletionKind::Variable),
            "Oracle 19c exposed a 21c associative iterand");
      const std::string iteratedRecords = "DECLARE TYPE rec_t IS RECORD (code NUMBER, title VARCHAR2(20)); "
          "TYPE recs_t IS TABLE OF rec_t INDEX BY PLS_INTEGER; recs recs_t; "
          "TYPE ids_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; ids ids_t; BEGIN ids := ids_t(";
      expect(completeOracle(iteratedRecords + "FOR rowdata IN VAL", 21), "VALUES OF", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR rowdata IN REP", 21), "REPEAT", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAI", 21), "PAIRS OF", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAIRS OF recs WHEN id", 21),
             "IDX", CompletionKind::Variable);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAIRS OF recs INDEX idx => rowdata.co", 21),
             "CODE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata IN VALUES OF recs WHEN rowdata.ti", 21),
             "TITLE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata IN (SELECT 1 AS code, 'title' AS title FROM dual) "
              "INDEX rowdata.co", 21), "CODE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata rec_t IN (SELECT 1 AS x, 'title' AS y FROM dual) "
              "INDEX rowdata.ti", 21), "TITLE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR idx, rowdata IN PAIRS OF (WITH data AS (SELECT 5 AS code FROM dual) "
              "SELECT * FROM data) INDEX idx => rowdata.co", 21), "CODE", CompletionKind::Column);
      expect(completeOracle(iteratedRecords + "FOR rowdata rec_t IN (EXE", 21), "EXECUTE IMMEDIATE", CompletionKind::Keyword);
      expect(completeOracle(iteratedRecords + "FOR rowdata rec_t IN (EXECUTE IMMEDIATE 'SELECT 1, ''t'' FROM dual') "
              "INDEX rowdata.co", 21), "CODE", CompletionKind::Column);
      const std::string iteratorCursor = "DECLARE TYPE ids_t IS TABLE OF NUMBER INDEX BY PLS_INTEGER; "
          "CURSOR catalog_cursor(amount NUMBER) IS SELECT amount code, 'name' title FROM dual; "
          "weak_cursor SYS_REFCURSOR; ids ids_t; BEGIN ids := ids_t(";
      expect(completeOracle(iteratorCursor + "FOR rowdata IN catalog_cur", 21), "CATALOG_CURSOR", CompletionKind::Cursor);
      expect(completeOracle(iteratorCursor + "FOR rowdata IN catalog_cursor(am", 21),
             "AMOUNT", CompletionKind::RoutineParameter);
      expect(completeOracle(iteratorCursor + "FOR rowdata IN catalog_cursor(5) INDEX rowdata.co", 21),
             "CODE", CompletionKind::Column);
      check(!find(completeOracle(iteratorCursor + "FOR rowdata IN weak_cur", 21), "WEAK_CURSOR", CompletionKind::Cursor),
            "a first weak cursor source was offered before the iterand type");
      expect(completeOracle(iteratorCursor + "FOR rowdata NUMBER IN weak_cur", 21), "WEAK_CURSOR", CompletionKind::Cursor);
      const std::string bulk = "DECLARE TYPE keys_type IS TABLE OF PLS_INTEGER; selected_keys keys_type; "
                               "row_ids SYS.ODCINUMBERLIST; selected_count NUMBER; BEGIN ";
      expect(completeOracle(bulk + "FORA", 19), "FORALL", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index ", 19), "IN", CompletionKind::Keyword);
      const auto bulkRange = completeOracle(bulk + "FORALL bulk_index IN ", 19);
      expect(bulkRange, "INDICES OF", CompletionKind::Keyword);
      expect(bulkRange, "VALUES OF", CompletionKind::Keyword);
      const auto bulkCollection = completeOracle(bulk + "FORALL bulk_index IN INDICES OF sele", 19);
      expect(bulkCollection, "SELECTED_KEYS", CompletionKind::Variable);
      check(!find(bulkCollection, "SELECTED_COUNT", CompletionKind::Variable),
            "FORALL collection source suggested a scalar variable");
      expect(completeOracle(bulk + "FORALL bulk_index IN INDICES OF selected_keys ", 19),
             "BETWEEN", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 SAVE ", 19),
             "EXCEPTIONS", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 SAVE EXCEPTIONS ", 19),
             "INSERT INTO", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 INSERT INTO dest VALUES (row_ids(bulk_ind", 19),
             "BULK_INDEX", CompletionKind::Variable);
      check(!find(completeOracle(bulk + "FORALL bulk_index IN 1..bulk_ind", 19),
                  "BULK_INDEX", CompletionKind::Variable),
            "FORALL index was offered within its own bounds");
      const auto implicitBulk = completeOracle(bulk + "selected_count := SQL%", 19);
      expect(implicitBulk, "BULK_ROWCOUNT", CompletionKind::Keyword);
      expect(implicitBulk, "BULK_EXCEPTIONS", CompletionKind::Keyword);
      expect(completeOracle(bulk + "selected_count := SQL%BULK_EXCEPTIONS.", 19),
             "COUNT", CompletionKind::Keyword);
      const auto detail = completeOracle(bulk + "selected_count := SQL%BULK_EXCEPTIONS(1).ERROR_", 19);
      expect(detail, "ERROR_CODE", CompletionKind::Keyword);
      expect(detail, "ERROR_INDEX", CompletionKind::Keyword);
      expect(completeOracle(bulk + "selected_count := SQL%BULK_ROWCOUNT(selected_c", 19),
             "SELECTED_COUNT", CompletionKind::Variable);
      expect(completeOracle(bulk + "selected_count := SQLCO", 19), "SQLCODE", CompletionKind::Function);
      expect(completeOracle(bulk + "selected_count := STANDARD.SQLER", 19), "SQLERRM", CompletionKind::Function);
      expect(completeOracle(bulk + "DBMS_OUTPUT.PUT_LINE(SQLCO", 19), "SQLCODE", CompletionKind::Function);
      expect(completeOracle(bulk + "IF SQLCO", 19), "SQLCODE", CompletionKind::Function);
      check(!find(completeOracle("BEGIN SELECT SQLCO", 19), "SQLCODE", CompletionKind::Function),
            "embedded SQL offered the PL/SQL error status");
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 EXEC", 19),
             "EXECUTE IMMEDIATE", CompletionKind::Keyword);
      expect(completeOracle(bulk + "FORALL bulk_index IN 1..3 EXECUTE ", 19),
             "IMMEDIATE", CompletionKind::Keyword);
      const std::string immediate = "FORALL bulk_index IN 1..3 EXECUTE IMMEDIATE "
          "'delete from dest where id = :id returning id into :ret'";
      expect(completeOracle(bulk + immediate + " ", 19), "USING", CompletionKind::Keyword);
      expect(completeOracle(bulk + immediate + " USING row_ids(bulk_ind", 19),
             "BULK_INDEX", CompletionKind::Variable);
      expect(completeOracle(bulk + immediate + " USING row_ids(bulk_index) RETURNING BULK ", 19),
             "COLLECT", CompletionKind::Keyword);
      const auto destination = completeOracle(bulk + immediate +
          " USING row_ids(bulk_index) RETURNING BULK COLLECT INTO sele", 19);
      expect(destination, "SELECTED_KEYS", CompletionKind::Variable);
      check(!find(destination, "SELECTED_COUNT", CompletionKind::Variable),
            "Oracle BULK COLLECT offered a scalar output destination");
      check(!find(completeOracle("BEGIN FOR counter IN 1..9 B", 19), "BY", CompletionKind::Keyword),
            "Oracle 19c offered the 21c range clause");
      check(!find(completeOracle("DECLARE counter INT := 3; BEGIN FOR counter IN 1..cou", 19),
                  "COUNTER", CompletionKind::Variable),
            "Oracle 19c offered its unreadable loop index in the bounds");
    }
    for(auto dialect:{Dialect::PostgreSQL,Dialect::SQLite}) {
      auto r=complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE |)");
      expect(r,"CURRENT ROW",CompletionKind::Keyword);expect(r,"GROUP",CompletionKind::Keyword);expect(r,"TIES",CompletionKind::Keyword);expect(r,"NO OTHERS",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE NO |)"),"OTHERS",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE CURRENT |)"),"ROW",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING E|)"),"EXCLUDE",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT COUNT(*) OVER w FROM t WINDOW w AS(ROWS UNBOUNDED PRECEDING EXCLUDE T|)"),"TIES",CompletionKind::Keyword);
    }
    for (const auto dialect:{Dialect::PostgreSQL,Dialect::SQLite,Dialect::MySQL,Dialect::MariaDB,
                             Dialect::SQLServer,Dialect::Oracle,Dialect::TiDB,Dialect::OceanBase}) {
      expect(complete(dialect,"SELECT SUM(amount) OVER (PA|"),"PARTITION BY",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (PARTITION B|"),"BY",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (PARTITION BY id O|"),"ORDER BY",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BET|"),"BETWEEN",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BETWEEN UNBOUNDED P|"),"PRECEDING",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BETWEEN 3 PRECEDING A|"),"AND",CompletionKind::Keyword);
      expect(complete(dialect,"SELECT SUM(amount) OVER (ORDER BY id ROWS BETWEEN CURRENT ROW AND UNBOUNDED F|"),
             "FOLLOWING",CompletionKind::Keyword);
      auto catalog=fixture();
      if (dialect==Dialect::Oracle)
        catalog.tables.push_back({"app","PUBLIC","USERS",{{"NAME",ValueType::String}}});
      const auto relation=isMySqlDialect(dialect) || dialect==Dialect::SQLite?"users":
          dialect==Dialect::SQLServer?"[public].users":"public.users";
      const auto scope=complete(dialect,std::string("SELECT COUNT(*) OVER (PARTITION BY u.na| FROM ")+relation+" u",&catalog);
      check(find(scope,dialect==Dialect::Oracle?"NAME":"name",CompletionKind::Column) && scope.parsedScope,
            std::string("incomplete window lost source bindings in ")+dialectName(dialect));
    }
    {
      const auto pg=Dialect::PostgreSQL;
      const auto catalog=fixture();
      const auto direct=complete(pg,"SELECT COUNT(*) OVER fr| FROM public.users "
                                     "WINDOW framed AS (ORDER BY id ROWS UNBOUNDED PRECEDING)",&catalog);
      expect(direct,"framed",CompletionKind::Alias);
      check(!find(complete(pg,"SELECT COUNT(*) OVER (fr|) FROM public.users "
                              "WINDOW framed AS (ORDER BY id ROWS UNBOUNDED PRECEDING)",&catalog),
                  "framed",CompletionKind::Alias),"window copy offered a declaration with its own frame");
      const auto copied=complete(pg,"SELECT COUNT(*) OVER (| ORDER BY id) FROM public.users "
                                     "WINDOW shared AS (PARTITION BY id), ordered AS (ORDER BY id)",&catalog);
      expect(copied,"shared",CompletionKind::Alias);
      check(!find(copied,"ordered",CompletionKind::Alias),"window copy offered a competing ORDER BY");
      check(!find(complete(pg,"SELECT COUNT(*) OVER (| PARTITION BY id) FROM public.users "
                              "WINDOW shared AS (PARTITION BY id)",&catalog),
                  "shared",CompletionKind::Alias),"window copy offered a parent beside PARTITION BY");
      expect(complete(pg,"SELECT COUNT(*) OVER \"Daily|\" FROM public.users "
                         "WINDOW \"Daily Reports\" AS (ORDER BY id)",&catalog),"Daily Reports",CompletionKind::Alias);
      const auto outer=complete(pg,"SELECT COUNT(*) OVER | FROM (SELECT id,COUNT(*) OVER inner_w FROM public.users "
                                  "WINDOW inner_w AS ()) q WINDOW outer_w AS (ORDER BY id)",&catalog);
      expect(outer,"outer_w",CompletionKind::Alias);
      check(!find(outer,"inner_w",CompletionKind::Alias),"named window candidate escaped a nested SELECT");
      expect(complete(Dialect::MySQL,"SELECT COUNT(*) OVER ow| FROM users WINDOW owned_w AS (ORDER BY id)",&catalog),
             "owned_w",CompletionKind::Alias);
      const auto inlineWindow=complete(Dialect::SQLServer,"SELECT COUNT(*) OVER |");
      expect(inlineWindow,"PARTITION BY",CompletionKind::Keyword);
      const auto *partition=find(inlineWindow,"PARTITION BY",CompletionKind::Keyword);
      check(partition->insertText=="(PARTITION BY )" && partition->cursor+1==partition->insertText.size(),
            "OVER snippet did not place the caret inside parentheses");
      check(find(complete(pg,"SELECT (SELECT COUNT(*) OVER (ORDER BY u.na| FROM public.users u);",&catalog),
                 "name",CompletionKind::Column),"nested window recovery closed its query before FROM");
      expect(complete(pg,"SELECT COUNT(*) OVER (ORDER BY id NULLS F|)"),"FIRST",CompletionKind::Keyword);
      expect(complete(pg,"SELECT COUNT(*) OVER (ORDER BY id GR|)"),"GROUPS",CompletionKind::Keyword);
      check(!find(complete(Dialect::SQLServer,"SELECT COUNT(*) OVER (ORDER BY id NULLS F|)"),
                  "FIRST",CompletionKind::Keyword),"SQL Server window offered NULLS FIRST");
      check(!find(complete(Dialect::SQLServer,"SELECT COUNT(*) OVER (ORDER BY id RANGE 1 P|)"),
                  "PRECEDING",CompletionKind::Keyword) &&
            !compile(Dialect::SQLServer,"SELECT COUNT(*) OVER (ORDER BY id RANGE 1 PRECEDING) FROM t")->syntaxValid,
            "SQL Server accepted a numeric RANGE frame offset");
      check(!find(complete(Dialect::MySQL,"SELECT COUNT(*) OVER (ORDER BY id GR|)"),
                  "GROUPS",CompletionKind::Keyword),"MySQL window offered unsupported GROUPS frame");
      expect(complete(pg,"SELECT COUNT(*) OVER w FROM users WINDOW first AS (ORDER BY id), w AS (PA|",&catalog),
             "PARTITION BY",CompletionKind::Keyword);
      CompletionOptions punctuation;
      punctuation.columnListOnly=true;
      const std::string opening="SELECT COUNT(*) OVER (";
      expect(completeSql(pg,opening,opening.size(),&catalog,{"app","public",pg},punctuation),
             "PARTITION BY",CompletionKind::Keyword);
    }
    {
      auto r=complete(Dialect::MySQL,"SELECT CAST(1 AS |)");
      expect(r,"SIGNED",CompletionKind::Type);expect(r,"UNSIGNED",CompletionKind::Type);
      check(!find(r,"INTEGER",CompletionKind::Type) && !find(r,"VARCHAR",CompletionKind::Type),"MySQL CAST completion suggests invalid declaration targets");
      expect(complete(Dialect::MySQL,"CREATE TABLE t(id I|)"),"INTEGER",CompletionKind::Type);
      expect(complete(Dialect::PostgreSQL,"SELECT CAST(1 AS I|)"),"INTEGER",CompletionKind::Type);
    }
    {
      auto catalog=fixture();
      auto field=complete(Dialect::PostgreSQL,"SELECT EXTRACT(Y| FROM created_at) FROM users;",&catalog);
      expect(field,"YEAR",CompletionKind::Keyword);
      for(const auto &item:field.items)check(item.kind==CompletionKind::Keyword,"EXTRACT field polluted by columns/functions");
      expect(complete(Dialect::PostgreSQL,"SELECT EXTRACT(YEAR F|)", &catalog),"FROM",CompletionKind::Keyword);
      expect(complete(Dialect::PostgreSQL,"SELECT EXTRACT(YEAR FROM u.|) FROM users u;",&catalog),"id",CompletionKind::Column);
      expect(complete(Dialect::PostgreSQL,"SELECT INTERVAL '1' DAY TO S|"),"SECOND",CompletionKind::Keyword);
      const auto intervalType = complete(Dialect::Oracle, "CREATE TABLE t (d INTERVAL |)");
      expect(intervalType, "DAY", CompletionKind::Keyword);
      expect(intervalType, "YEAR", CompletionKind::Keyword);
      check(!find(intervalType, "HOUR", CompletionKind::Keyword), "Oracle type narrowed to literal");
      const auto dayType = complete(Dialect::Oracle, "SELECT CAST(NULL AS INTERVAL DAY(4) TO |) FROM SYS.DUAL");
      expect(dayType, "SECOND", CompletionKind::Keyword);
      check(!find(dayType, "MINUTE", CompletionKind::Keyword), "Oracle interval column permits partial qualifier");
      expect(complete(Dialect::Oracle, "CREATE TABLE t (d INTERVAL YEAR(3) TO M|)"), "MONTH", CompletionKind::Keyword);
      const auto dayLiteral = complete(Dialect::Oracle, "SELECT INTERVAL '3 04:05' DAY TO | FROM SYS.DUAL");
      expect(dayLiteral, "MINUTE", CompletionKind::Keyword);
      expect(dayLiteral, "HOUR", CompletionKind::Keyword);
      const auto qualifier = complete(Dialect::Oracle, "SELECT INTERVAL '2' | FROM SYS.DUAL");
      expect(qualifier, "MONTH", CompletionKind::Keyword);
      check(!find(qualifier, "AS", CompletionKind::Keyword), "Oracle literal missing qualifier");
      auto year=complete(Dialect::Oracle,"SELECT INTERVAL '1' YEAR TO | FROM SYS.DUAL;");
      expect(year,"MONTH",CompletionKind::Keyword);
      check(!find(year,"DAY",CompletionKind::Keyword),"year-month qualifier suggested a day-time field");
      expect(complete(Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL 1 D|"),"DAY",CompletionKind::Keyword);
      auto snippet=complete(Dialect::PostgreSQL,"SELECT EXT|");const auto *item=find(snippet,"EXTRACT template",CompletionKind::Snippet);
      check(item && item->insertText.substr(item->cursor,item->selection)=="2000-01-01","EXTRACT snippet selection misses value");
    }
    for(auto d:{Dialect::MySQL,Dialect::PostgreSQL,Dialect::Oracle}) {
      auto r=complete(d,"SELECT DA|");expect(r,"DATE literal",CompletionKind::Snippet);
      const auto *item=find(r,"DATE literal",CompletionKind::Snippet);
      check(item && item->insertText=="DATE '2000-01-01'","date snippet has no valid payload");
    }
    {
      auto catalog=fixture();
      const auto pg=Dialect::PostgreSQL, ms=Dialect::SQLServer;
      auto start=complete(pg,"SELECT |",&catalog);
      expect(start,"*",CompletionKind::Snippet);
      expect(start,"* FROM",CompletionKind::Snippet);
      auto wildcard=complete(pg,"SELECT * |",&catalog);
      check(!wildcard.items.empty() && wildcard.items.front().label=="FROM","SELECT star lacks FROM continuation");
      auto projection=complete(pg,"SELECT COUNT(*) |",&catalog);
      expect(projection,"FROM",CompletionKind::Keyword);
      expect(projection,"AS",CompletionKind::Keyword);
      check(!find(projection,"CREATE",CompletionKind::Keyword),"unrelated keyword in projection continuation");
      auto relation=complete(pg,"SELECT * FROM users u |",&catalog);
      check(!relation.items.empty() && relation.items.front().label=="WHERE","relation continuation priority");
      expect(relation,"LEFT JOIN",CompletionKind::Keyword);
      expect(complete(pg,"SELECT * FROM users u LEFT |",&catalog),"JOIN",CompletionKind::Keyword);
      expect(complete(pg,"SELECT * FROM users u JOIN orders o |",&catalog),"USING",CompletionKind::Keyword);
      check(!find(complete(ms,"SELECT * FROM users u JOIN orders o |",&catalog),"USING",CompletionKind::Keyword),
            "SQL Server join suggested USING");
      expect(complete(pg,"SELECT * FROM users u CROSS JOIN orders o |",&catalog),"WHERE",CompletionKind::Keyword);
      expect(complete(pg,"SELECT * FROM (SELECT id |) v;",&catalog),"FROM",CompletionKind::Keyword);
      expect(complete(pg,"SELECT id | FROM users;",&catalog),"AS",CompletionKind::Keyword);
      check(!find(complete(pg,"SELECT id | FROM users;",&catalog),"FROM",CompletionKind::Keyword),
            "duplicated following FROM");
      expect(complete(pg,"SELECT * FROM users WHERE |",&catalog),"id",CompletionKind::Column);
      auto comparison=complete(pg,"SELECT * FROM users WHERE id >= 2 |",&catalog);
      check(!comparison.items.empty() && comparison.items.front().label=="AND","comparison continuation priority");
      expect(comparison,"ORDER BY",CompletionKind::Keyword);
      auto between=complete(pg,"SELECT * FROM users WHERE id BETWEEN 2 |",&catalog);
      check(between.items.size()==1 && between.items.front().label=="AND","BETWEEN must continue with AND");
      expect(complete(pg,"SELECT id FROM users ORDER |",&catalog),"BY",CompletionKind::Keyword);
      expect(complete(pg,"SELECT id FROM users ORDER BY id |",&catalog),"NULLS LAST",CompletionKind::Keyword);
      check(!find(complete(ms,"SELECT id FROM users ORDER BY id |",&catalog),"NULLS LAST",CompletionKind::Keyword),
            "SQL Server ORDER BY suggested unsupported NULL placement");
    }
    {
      auto catalog = fixture();
      const auto pg = Dialect::PostgreSQL;
      auto view = catalog.tables.front();
      view.name = "users_view";
      view.kind = ObjectKind::View;
      catalog.tables.push_back(view);
      auto materialized = view;
      materialized.name = "users_snapshot";
      materialized.kind = ObjectKind::MaterializedView;
      catalog.tables.insert(catalog.tables.begin(), materialized);
      const auto lock = complete(pg, "LOCK |", &catalog);
      expect(lock, "TABLE", CompletionKind::Keyword);
      expect(lock, "ONLY", CompletionKind::Keyword);
      expect(lock, "users", CompletionKind::Table);
      expect(lock, "users_view", CompletionKind::View);
      check(!find(lock, "users_snapshot", CompletionKind::MaterializedView)
            && !find(lock, "generate_series", CompletionKind::Function),
            "LOCK TABLE offered a non-lockable PostgreSQL object");
      expect(complete(pg, "LOCK TABLE ONLY public.us|, orders IN ROW SHARE MODE;", &catalog),
             "users", CompletionKind::Table);
      expect(complete(pg, "LOCK TABLE users, o| IN ACCESS SHARE MODE;", &catalog),
             "orders", CompletionKind::Table);
      expect(complete(pg, "LOCK TABLE users IN SHA|"), "SHARE UPDATE EXCLUSIVE", CompletionKind::Keyword);
      expect(complete(pg, "LOCK TABLE users IN SHARE U|"), "UPDATE EXCLUSIVE", CompletionKind::Keyword);
      expect(complete(pg, "LOCK TABLE users IN SHARE UPDATE EXCLUSIVE M|"), "MODE", CompletionKind::Keyword);
      expect(complete(pg, "LOCK TABLE users IN ROW EXCLUSIVE MODE NO|"), "NOWAIT", CompletionKind::Keyword);
      expect(complete(pg, "CREATE PROCEDURE lock_users() LANGUAGE plpgsql AS $$ BEGIN "
                          "LOCK TABLE us| IN ACCESS SHARE MODE; END; $$;", &catalog),
             "users", CompletionKind::Table);
      const auto ora = Dialect::Oracle;
      MemoryCatalog oracle;
      auto users = catalog.tables[1];
      users.name = "USERS";
      users.schema = "APP";
      oracle.tables.push_back(users);
      expect(complete(ora, "LOCK T|"), "TABLE", CompletionKind::Keyword);
      expect(complete(ora, "LOCK TABLE APP.U| IN SHARE MODE;", &oracle, "APP"),
             "USERS", CompletionKind::Table);
      expect(complete(ora, "LOCK TABLE APP.USERS PARTITION (Q4) I|"), "IN", CompletionKind::Keyword);
      expect(complete(ora, "LOCK TABLE USERS IN SHARE U|"), "UPDATE", CompletionKind::Keyword);
      expect(complete(ora, "LOCK TABLE USERS IN EXCLUSIVE MODE W|"), "WAIT", CompletionKind::Keyword);
      check(!find(complete(ora, "LOCK TABLE USERS IN A|"), "ACCESS SHARE", CompletionKind::Keyword),
            "Oracle received a PostgreSQL-only lock mode");
      expect(complete(ora, "CREATE PROCEDURE hold_users AS BEGIN LOCK TABLE APP.U| IN SHARE MODE; END;",
             &oracle, "APP"), "USERS", CompletionKind::Table);
    }
    {
      const auto oracle = Dialect::Oracle;
      MemoryCatalog catalog;
      catalog.tables.push_back({"app", "APP", "CUSTOMERS",
          {{"ID", ValueType::Integer}, {"QUANTITY", ValueType::Integer}}, true, true});
      const std::string header =
          "CREATE OR REPLACE PACKAGE BODY store_api AS cached_total NUMBER := 0; "
          "FUNCTION adjust_total(p_count NUMBER) RETURN NUMBER IS "
          "BEGIN RETURN p_count + 1; END adjust_total; "
          "PROCEDURE refresh_total(p_customer NUMBER) IS local_qty NUMBER; BEGIN ";
      const std::string trailer =
          "; cached_total := adjust_total(local_qty); END refresh_total; "
          "BEGIN refresh_total(1); END store_api;";
      expect(complete(oracle, header + "SELECT q.qu| INTO local_qty FROM customers q "
             "WHERE q.id=p_customer" + trailer, &catalog, "APP"), "QUANTITY", CompletionKind::Column);
      expect(complete(oracle, header + "SELECT q.quantity INTO local_qty FROM cu| q "
             "WHERE q.id=p_customer" + trailer, &catalog, "APP"), "CUSTOMERS", CompletionKind::Table);
      expect(complete(oracle, header + "SELECT q.quantity INTO local_qty FROM customers q "
             "WHERE q.id=p_cus|" + trailer, &catalog, "APP"), "P_CUSTOMER", CompletionKind::Variable);
      expect(complete(oracle, header + "cached_total := adj|" + trailer, &catalog, "APP"),
             "ADJUST_TOTAL", CompletionKind::Function);
      expect(complete(oracle, header + "cache| := 1" + trailer, &catalog, "APP"),
             "CACHED_TOTAL", CompletionKind::Variable);
      expect(complete(oracle, header + "NULL" + trailer +
             "\n/\nBEGIN SEL|; END;", &catalog, "APP"), "SELECT", CompletionKind::Keyword);
      expect(complete(oracle, header + "NULL; END refresh_total; BEGIN ref|; END store_api;",
             &catalog, "APP"), "REFRESH_TOTAL", CompletionKind::Procedure);
      check(!find(complete(oracle, header + "NULL" + trailer +
             "\n/\nBEGIN ref|; END;", &catalog, "APP"), "REFRESH_TOTAL", CompletionKind::Procedure),
             "private member appeared outside its Oracle package");
      catalog.objects.push_back({CatalogObjectKind::Package, "app", "APP", "STORE_API", {}, {}});
      expect(complete(oracle, "CREATE OR REPLACE PACKAGE BODY APP.sto|", &catalog, "APP"),
             "STORE_API", CompletionKind::Package);
      expect(complete(oracle, "DROP PACKAGE BODY APP.sto|", &catalog, "APP"),
             "STORE_API", CompletionKind::Package);
      const std::string specification =
          "CREATE PACKAGE store_api AS PROCEDURE first_run; PROCEDURE later_run(p_key NUMBER); "
          "FUNCTION later_calc(p_val NUMBER) RETURN NUMBER; END store_api;\n/\n";
      const std::string publicBody =
          "CREATE PACKAGE BODY store_api AS PROCEDURE first_run AS n NUMBER; BEGIN ";
      const std::string publicTail =
          " END first_run; PROCEDURE later_run(p_key NUMBER) AS BEGIN NULL; END; "
          "FUNCTION later_calc(p_val NUMBER) RETURN NUMBER IS BEGIN RETURN p_val; END; END store_api;";
      expect(complete(oracle, specification + publicBody + "later_r|;" + publicTail, &catalog, "APP"),
             "LATER_RUN", CompletionKind::Procedure);
      expect(complete(oracle, specification + publicBody + "n := later_c|;" + publicTail, &catalog, "APP"),
             "LATER_CALC", CompletionKind::Function);
      const auto preserved = complete(oracle, specification +
          "DROP PACKAGE BODY store_api; BEGIN store_api.later_r|; END;", &catalog, "APP");
      expect(preserved, "LATER_RUN", CompletionKind::Procedure);
    }
    {
      const auto pg = Dialect::PostgreSQL;
      auto catalog = fixture();
      auto view = catalog.tables.front();
      view.name = "users_view";
      view.kind = ObjectKind::View;
      catalog.tables.push_back(view);
      const auto target = complete(pg, "CREATE POLICY active ON public.us| FOR SELECT USING (id > 0)",
                                   &catalog);
      expect(target, "users", CompletionKind::Table);
      check(!find(target, "users_view", CompletionKind::View), "row policy table site offered a view");
      expect(complete(pg, "CREATE POLICY active ON users AS RE|"), "RESTRICTIVE", CompletionKind::Keyword);
      expect(complete(pg, "CREATE POLICY active ON users FOR UP|"), "UPDATE", CompletionKind::Keyword);
      expect(complete(pg, "CREATE POLICY active ON users TO PUB|"), "PUBLIC", CompletionKind::Keyword);
      expect(complete(pg, "ALTER POLICY active ON users REN|"), "RENAME TO", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE public.u| ENABLE ROW LEVEL SECURITY", &catalog), "users", CompletionKind::Table);
      expect(complete(pg, "ALTER TABLE users EN|"), "ENABLE ROW LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users DISABLE |"), "ROW LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users ENABLE ROW LE|"), "LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users NO F|"), "FORCE ROW LEVEL SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "ALTER TABLE users NO FORCE ROW LEVEL SE|"), "SECURITY", CompletionKind::Keyword);
      expect(complete(pg, "DROP POLICY IF EX|"), "EXISTS", CompletionKind::Keyword);
      expect(complete(pg, "CREATE POLICY active ON users USING (na| = 'guest')", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "CREATE POLICY active ON users WITH CHECK (users.na| = 'guest')", &catalog),
             "name", CompletionKind::Column);
      expect(complete(pg, "CREATE POLICY active ON users USING (calc|(id) > 0)", &catalog),
             "calculate", CompletionKind::Function);
      expect(complete(pg, "ALTER POLICY active ON users USING (EXISTS (SELECT 1 FROM ord|))", &catalog),
             "orders", CompletionKind::Table);
      const auto insert = complete(pg, "CREATE POLICY active ON users FOR INSERT |", &catalog);
      expect(insert, "WITH CHECK", CompletionKind::Keyword);
      check(!find(insert, "USING", CompletionKind::Keyword), "INSERT policy completion offered USING");
    }
}

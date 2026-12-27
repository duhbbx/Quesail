// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include <algorithm>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace quesail::sql;
using compiler::Dialect;
using compiler::FormatOptions;
using compiler::FormatStyle;
using compiler::SqlExtension;

bool hasRule(const std::vector<compiler::Diagnostic> &diags, const std::string &ruleId) {
  for (const auto &d : diags) {
    if (d.ruleId == ruleId) return true;
  }
  return false;
}

std::string applyTextEdits(const std::string &source,
                           const std::vector<compiler::TextEdit> &edits) {
  std::vector<compiler::TextEdit> sorted = edits;
  std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) {
    return a.range.begin > b.range.begin;
  });
  std::string out = source;
  for (const auto &e : sorted) {
    assert(e.range.begin <= e.range.end && e.range.end <= out.size());
    out.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
  }
  return out;
}

FormatOptions damengOpts() {
  FormatOptions opts;
  opts.language.extension = SqlExtension::Dameng;
  opts.bestEffortOnSyntaxError = true;
  return opts;
}

const std::vector<const char *> kAllPresets = {
    "Readable", "Compact", "Expanded", "River",
    "Navicat", "DataGrip", "PgFormatter", "OneLine"};

std::vector<std::string> collectCstComments(Dialect dialect,
                                            std::string_view sql,
                                            const compiler::LanguageOptions &langOpts) {
  std::vector<std::string> comments;
  const auto parsed = cst::parseSqlCst(dialect, sql, langOpts);
  if (!parsed.green) return comments;
  auto collectTrivia = [&](const std::vector<cst::GreenTrivia> &trivia) {
    for (const auto &tr : trivia) {
      if (tr.kind == cst::SyntaxKind::LineCommentTrivia ||
          tr.kind == cst::SyntaxKind::BlockCommentTrivia) {
        comments.push_back(tr.text);
      }
    }
  };
  std::function<void(const cst::GreenNode &)> walk = [&](const cst::GreenNode &node) {
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const cst::GreenNode>>(ch)) {
        if (const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch)) {
          walk(*sub);
        }
      } else if (const auto &tk = std::get<std::shared_ptr<const cst::GreenToken>>(ch)) {
        if (!tk) continue;
        collectTrivia(tk->leadingTrivia);
        collectTrivia(tk->trailingTrivia);
      }
    }
  };
  walk(*parsed.green);
  return comments;
}

void checkThreeInvariantCorpusGate() {
  struct CorpusEntry {
    const char *label;
    Dialect dialect;
    SqlExtension extension;
    const char *sql;
  };
  const std::vector<CorpusEntry> kMultiDialectCorpus = {
      {"postgres_select_comments", Dialect::PostgreSQL, SqlExtension::None,
       "/* lead */ select a, -- col a\n b /* col b */ from t where a=1 and b='x' order by a desc; -- tail"},
      {"postgres_cte_window", Dialect::PostgreSQL, SqlExtension::None,
       "with r as (select id, dept, row_number() over (partition by dept order by sal desc) rn from emp) select id, rn from r where rn<=3;"},
      {"postgres_ddl", Dialect::PostgreSQL, SqlExtension::None,
       "create table orders (id bigserial primary key, note text not null, amt numeric(12,2) default 0);"},
      {"postgres_upsert", Dialect::PostgreSQL, SqlExtension::None,
       "insert into kv (k, v) values ('a', 1), ('b', 2) on conflict (k) do update set v = excluded.v;"},
      {"mysql_join_comments", Dialect::MySQL, SqlExtension::None,
       "select /* pick */ u.id, o.total from users u left join orders o on u.id=o.user_id where o.status='PAID' order by o.total desc limit 10;"},
      {"mysql_ddl_options", Dialect::MySQL, SqlExtension::None,
       "create table items (id int primary key, label varchar(128)) engine=InnoDB default charset=utf8mb4 row_format=dynamic;"},
      {"mariadb_cte_union", Dialect::MariaDB, SqlExtension::None,
       "select id, name from t1 where active=1 union all select id, name from t2 where active=1 order by id;"},
      {"sqlite_json_values", Dialect::SQLite, SqlExtension::None,
       "insert into notes (id, body) values (1, 'hello'), (2, 'world');"},
      {"sqlite_select_case", Dialect::SQLite, SqlExtension::None,
       "select id, case when amt>100 then 'BIG' else 'SMALL' end as bucket from sales group by id, bucket;"},
      {"oracle_hier", Dialect::Oracle, SqlExtension::None,
       "select department_id, department_name from departments start with parent_id is null connect by prior department_id=parent_id;"},
      {"oracle_merge", Dialect::Oracle, SqlExtension::None,
       "merge into dst t using (select id, val from src) s on (t.id=s.id) when matched then update set t.val=s.val when not matched then insert (id, val) values (s.id, s.val);"},
      {"dameng_compat", Dialect::Oracle, SqlExtension::Dameng,
       "select employee_id, -- id\nemployee_name from employees where dept_id='D01' and salary>=3000;"},
      {"sqlserver_hints", Dialect::SQLServer, SqlExtension::None,
       "select o.id, c.name from dbo.orders o with (nolock) join dbo.customers c with (nolock) on c.id=o.customer_id where o.total>10;"},
      {"sqlserver_top", Dialect::SQLServer, SqlExtension::None,
       "select top 10 id, name from dbo.items where active=1 order by id desc;"},
      {"db2_select", Dialect::Db2, SqlExtension::None,
       "select id, name from schema1.emp where status='A' fetch first 5 rows only;"},
      {"duckdb_select", Dialect::PostgreSQL, SqlExtension::DuckDb,
       "select id, sum(amount) as total from events where status='ok' group by id order by total desc;"},
      {"clickhouse_select", Dialect::MySQL, SqlExtension::ClickHouse,
       "select user_id, count() as cnt from events where event_date >= '2026-01-01' group by user_id order by cnt desc limit 20;"},
      {"cockroach_select", Dialect::PostgreSQL, SqlExtension::CockroachDb,
       "select id, balance from accounts where balance > 0 order by id limit 5;"},
      {"tidb_ddl", Dialect::TiDB, SqlExtension::None,
       "create table t_tidb (id bigint primary key, name varchar(64)) engine=InnoDB;"},
      {"oceanbase_select", Dialect::OceanBase, SqlExtension::None,
       "select id, name from users where tenant_id=1 and status='ACTIVE';"},
      {"snowflake_select", Dialect::Snowflake, SqlExtension::None,
       "select id, amount from analytics.sales where region='US' order by amount desc;"},
      {"bigquery_select", Dialect::GoogleSql, SqlExtension::BigQuery,
       "select id, name from `proj.ds.tbl` where active=true limit 10;"},
      {"trino_select", Dialect::Trino, SqlExtension::None,
       "select id, count(*) as c from hive.sales.orders group by id order by c desc;"},
      {"spark_select", Dialect::SparkSql, SqlExtension::None,
       "select t.id from (select 3 as id) t distribute by t.id sort by t.id desc nulls last;"},
      {"firebird_select", Dialect::Firebird, SqlExtension::None,
       "select first 5 id, name from customers where active=1 order by id;"},
  };

  std::size_t totalChecks = 0;
  std::size_t idempotentPass = 0;
  std::size_t commentPass = 0;
  std::size_t syntaxPass = 0;
  std::vector<std::string> failures;

  for (const auto &entry : kMultiDialectCorpus) {
    FormatOptions opts;
    opts.language.extension = entry.extension;
    opts.bestEffortOnSyntaxError = true;
    const auto origComp = compiler::compile(entry.dialect, entry.sql, opts.language);
    const auto origComments = collectCstComments(entry.dialect, entry.sql, opts.language);
    for (const char *preset : kAllPresets) {
      ++totalChecks;
      const FormatStyle style = compiler::formatPreset(preset);
      const auto r1 = cst::formatSqlPreferred(entry.dialect, entry.sql, style, opts);
      const auto r2 = r1.ok() ? cst::formatSqlPreferred(entry.dialect, r1.sql, style, opts)
                              : compiler::FormatResult{};
      const bool idemOk = r1.ok() && r2.ok() && r2.sql == r1.sql;
      if (idemOk) ++idempotentPass;
      else failures.push_back(std::string("IDEM ") + entry.label + "/" + preset);

      const auto fmtComments = r1.ok() ? collectCstComments(entry.dialect, r1.sql, opts.language)
                                       : std::vector<std::string>{};
      const bool cmtOk = r1.ok() && fmtComments == origComments;
      if (cmtOk) ++commentPass;
      else failures.push_back(std::string("COMMENT ") + entry.label + "/" + preset);

      const auto fmtComp = r1.ok() ? compiler::compile(entry.dialect, r1.sql, opts.language)
                                   : std::unique_ptr<compiler::Compilation>{};
      const bool synOk = r1.ok() && fmtComp && (fmtComp->syntaxValid == origComp->syntaxValid);
      if (synOk) ++syntaxPass;
      else failures.push_back(std::string("SYNTAX ") + entry.label + "/" + preset +
                              " (orig=" + std::to_string(origComp->syntaxValid) +
                              " fmt=" + std::to_string(fmtComp ? fmtComp->syntaxValid : false) + ")");
    }
  }

  std::cout << "3-invariant corpus gate: total=" << totalChecks
            << " idempotent=" << idempotentPass << "/" << totalChecks
            << " comments=" << commentPass << "/" << totalChecks
            << " syntax=" << syntaxPass << "/" << totalChecks << "\n";
  if (!failures.empty()) {
    for (const auto &f : failures) {
      std::cerr << "FAIL: " << f << "\n";
    }
    assert(false);
  }
}

void checkCorpusPresetMatrixAndIdempotency() {
  // Representative golden corpus covering scenarios 1..30 (messy, joins, CTE, window,
  // CASE, CONNECT BY, set ops, DDL, INSERT VALUES, UPDATE/DELETE, PL/SQL, MERGE, full-width).
  const std::vector<const char *> kCoreCases = {
      // 1. Multi-table join on one line
      "select e.employee_id,e.employee_name,d.department_name,s.salary from employees e join departments d on e.dept_id=d.department_id left join salary_history s on e.employee_id=s.employee_id where e.status='ACTIVE' and d.parent_id is not null order by d.department_name,e.salary desc;",
      // 2-4. Mixed case + interleaved comments
      "SELECT /* pick */ Employee_ID, -- id\nemployee_name /* name */ FROM employees -- tbl\nWHERE /* filter */ Dept_Id='D01' AND Status='ACTIVE' ORDER BY salary DESC;",
      // 5. Nested subqueries
      "SELECT * FROM (SELECT employee_id,employee_name,salary FROM employees WHERE dept_id IN (SELECT department_id FROM departments WHERE parent_id IS NULL)) t1 WHERE t1.salary>3000 ORDER BY t1.salary DESC;",
      // 6. CTE chain
      "WITH a AS (SELECT department_id,department_name FROM departments WHERE parent_id IS NULL), b AS (SELECT department_id,department_name,parent_id FROM departments WHERE parent_id IS NOT NULL) SELECT a.department_id AS root_id,b.department_id AS child_id FROM a JOIN b ON a.department_id=b.parent_id;",
      // 7. Window functions
      "SELECT employee_id,row_number() OVER (PARTITION BY dept_id ORDER BY salary DESC) rn,sum(salary) OVER (PARTITION BY dept_id) dept_total FROM employees WHERE status='ACTIVE';",
      // 8. Nested CASE + COUNT(CASE ...)
      "SELECT employee_id,COUNT(CASE WHEN salary<3000 THEN 1 END) AS low_cnt,CASE WHEN salary<3000 THEN 'LOW' WHEN salary<6000 THEN CASE WHEN performance_grade='A' THEN 'MID_A' ELSE 'MID_B' END ELSE 'HIGH' END AS grade FROM employees GROUP BY employee_id;",
      // 9. Hierarchical query
      "SELECT department_id,department_name,parent_id,level,sys_connect_by_path(department_name,'/') path,connect_by_root department_name root_name,connect_by_isleaf is_leaf FROM departments START WITH parent_id IS NULL CONNECT BY PRIOR department_id=parent_id;",
      // 10. Set operations
      "SELECT employee_id,employee_name FROM employees WHERE dept_id='D01' UNION ALL SELECT employee_id,employee_name FROM employees WHERE dept_id='D02' ORDER BY employee_id;",
      // 11. DDL
      "CREATE TABLE t_bad(id number(10) PRIMARY KEY,name varchar2(100) NOT NULL,created_at date DEFAULT sysdate,dept_id varchar2(20) REFERENCES departments(department_id));",
      // 12. Multi-row INSERT VALUES
      "INSERT INTO employees(employee_id,employee_name,salary,dept_id,status) VALUES('E101','A',5000,'D01','ACTIVE'),('E102','B',6000,'D01','ACTIVE'),('E103','C',7000,'D02','ACTIVE');",
      // 13-14. UPDATE & DELETE subqueries
      "update employees set salary=salary*1.1 where dept_id in(select department_id from departments where parent_id='D00') and status='ACTIVE';",
      "delete from salary_history where employee_id in(select employee_id from employees where status='INACTIVE') and effective_date<add_months(sysdate,-24);",
      // 15-18. PL/SQL anonymous block, function, procedure, trigger
      "declare v_cnt number:=0; begin for r in(select employee_id from employees where dept_id='D01')loop v_cnt:=v_cnt+1; if v_cnt>10 then exit; end if; end loop; end;\n/",
      "create or replace function f_bad(p_id in varchar2)return varchar2 as v_name varchar2(100);begin select employee_name into v_name from employees where employee_id=p_id;return v_name;exception when no_data_found then return 'NONE';end;\n/",
      "create or replace procedure p_bad(p_dept in varchar2,p_out out varchar2)as v_cnt number:=0;begin select count(*)into v_cnt from employees where dept_id=p_dept;p_out:='CNT='||v_cnt;exception when others then p_out:='ERR';end;\n/",
      "create or replace trigger trg_bad before insert on employees for each row begin if:new.salary<0 then raise_application_error(-20001,'salary negative');end if;end;\n/",
      // 19-27. Quotes, operators, parens, literals, Dameng compat
      "select 'it''s'||' '||employee_name as label,salary*1.1+100 as adj,1_000_000 as big_num,1.5e3 as sci_num from employees where salary>=3000 and status<>'INACTIVE';",
      "select `employee_id`,\"employee_name\",[salary] from employees where dept_id='D01';",
      "select * from employees where hire_date>=date'2020-01-01' and hire_date<=to_date('2023-12-31','yyyy-mm-dd');",
      // 29. MERGE statement
      "merge into dept_audit_tree t using(select department_id,department_name from departments) s on(t.dept_id=s.department_id) when matched then update set t.dept_name=s.department_name,t.sync_time=sysdate when not matched then insert(t.dept_id,t.dept_name,t.sync_time) values(s.department_id,s.department_name,sysdate);",
      // 30. Full-width punctuation
      "select employee_id，employee_name from employees where dept_id＝'D01'；",
      // Compound boolean parenthesized group
      "select employee_id from employees where ((dept_id='D01' and salary>=3000 and status='ACTIVE') or (dept_id='D02' and performance_grade='A' and salary>=5000));",
  };

  const FormatOptions opts = damengOpts();
  std::size_t coreTotal = 0;
  std::size_t coreIdem = 0;
  std::size_t coreComments = 0;
  std::size_t coreSyntax = 0;
  for (std::size_t ci = 0; ci < kCoreCases.size(); ++ci) {
    const auto origComments = collectCstComments(Dialect::Oracle, kCoreCases[ci], opts.language);
    const auto origComp = compiler::compile(Dialect::Oracle, kCoreCases[ci], opts.language);
    for (const char *preset : kAllPresets) {
      ++coreTotal;
      const FormatStyle style = compiler::formatPreset(preset);
      const auto r1 = cst::formatSqlPreferred(Dialect::Oracle, kCoreCases[ci], style, opts);
      assert(r1.ok());
      const auto r2 = cst::formatSqlPreferred(Dialect::Oracle, r1.sql, style, opts);
      assert(r2.ok() && r2.sql == r1.sql);
      ++coreIdem;

      const auto fmtComments = collectCstComments(Dialect::Oracle, r1.sql, opts.language);
      if (fmtComments != origComments) {
        std::cerr << "Comment mismatch on core case " << ci << " preset " << preset << "\n";
        assert(false);
      }
      ++coreComments;

      const auto fmtComp = compiler::compile(Dialect::Oracle, r1.sql, opts.language);
      if (fmtComp->syntaxValid != origComp->syntaxValid) {
        std::cerr << "Syntax validity changed on core case " << ci << " preset " << preset
                  << " (orig=" << origComp->syntaxValid << " fmt=" << fmtComp->syntaxValid << ")\n"
                  << "--- ORIG ---\n" << kCoreCases[ci]
                  << "\n--- FMT ---\n" << r1.sql << "\n";
        assert(false);
      }
      ++coreSyntax;
    }
  }
  std::cout << "Core 80-corpus 3-invariant gate: total=" << coreTotal
            << " idempotent=" << coreIdem << "/" << coreTotal
            << " comments=" << coreComments << "/" << coreTotal
            << " syntax=" << coreSyntax << "/" << coreTotal << "\n";
}

void checkTier1DeepeningLayout() {
  FormatOptions strictOpts = damengOpts();
  strictOpts.bestEffortOnSyntaxError = false;
  const FormatStyle style = compiler::formatPreset("Navicat");

  // MERGE formatted directly by Tier 1 recursive CST engine.
  const std::string mergeSql =
      "merge into dept_audit_tree t using(select department_id,department_name from departments) s on(t.dept_id=s.department_id) when matched then update set t.dept_name=s.department_name,t.sync_time=sysdate when not matched then insert(t.dept_id,t.dept_name,t.sync_time) values(s.department_id,s.department_name,sysdate);";
  const auto mergeRes = cst::formatSqlCstPreservingTrivia(Dialect::Oracle, mergeSql, style, strictOpts);
  assert(mergeRes.ok && mergeRes.verbatimErrorStatements == 0);
  assert(mergeRes.sql.find("\nUSING ") != std::string::npos);
  assert(mergeRes.sql.find("\nWHEN MATCHED THEN") != std::string::npos);
  assert(mergeRes.sql.find("\nWHEN NOT MATCHED THEN") != std::string::npos);
  assert(mergeRes.sql.find("\n    UPDATE") != std::string::npos);
  assert(mergeRes.sql.find("\n    INSERT") != std::string::npos);

  // Hierarchical query stays inside Tier 1 and keeps START WITH / CONNECT BY on clean lines.
  const std::string hierSql =
      "WITH dept_tree AS (SELECT department_id,parent_id FROM departments START WITH parent_id IS NULL CONNECT BY PRIOR department_id=parent_id) SELECT * FROM dept_tree;";
  const auto hierRes = cst::formatSqlCstPreservingTrivia(Dialect::Oracle, hierSql, style, strictOpts);
  assert(hierRes.ok && hierRes.verbatimErrorStatements == 0);
  assert(hierRes.sql.find("START WITH") != std::string::npos);
  assert(hierRes.sql.find("CONNECT BY PRIOR") != std::string::npos);

  // Compound parenthesized boolean group wraps cleanly inside Tier 1.
  const std::string boolSql =
      "SELECT employee_id FROM employees WHERE ((dept_id='D01' AND salary>=3000 AND status='ACTIVE') OR (dept_id='D02' AND salary>=5000 AND status='PROBATION'));";
  const auto boolRes = cst::formatSqlCstPreservingTrivia(Dialect::Oracle, boolSql, style, strictOpts);
  assert(boolRes.ok && boolRes.verbatimErrorStatements == 0);
  assert(boolRes.sql.find("\n") != std::string::npos);
}

void checkEdgeCases31To80FormattingAndIsolation() {
  const std::string script31To80 =
      "-- 31. 全角括号混入\n"
      "select employee_id from employees where (dept_id＝'D01'）and salary>3000;\n\n"
      "-- 32. 字符串内嵌未转义双引号\n"
      "select \"名字\" from employees where employee_name=\"张三\";\n\n"
      "-- 33. 反斜杠转义未处理\n"
      "select 'C:\\path\\' || employee_name from employees;\n\n"
      "-- 34. 多行字符串字面量跨行\n"
      "select '第一行\n第二行\n第三行' as multi_line from dual;\n\n"
      "-- 35. 十六进制字面量\n"
      "select 0x1F, X'1F', 0b1010 from dual;\n\n"
      "-- 40. 嵌套注释\n"
      "select /* 外层 /* 内层 */ 外层继续 */ employee_id from employees;\n\n"
      "-- 45. 括号不匹配（缺少右括号）\n"
      "select employee_id from employees where (dept_id='D01' and salary>3000;\n\n"
      "-- 46. 括号不匹配（多出右括号）\n"
      "select employee_id from employees where dept_id='D01' and salary>3000);\n\n"
      "-- 47. 引号不匹配（缺少右引号）\n"
      "select 'unclosed string from dual;\n\n"
      "-- 48. 标识符用双引号包裹且含特殊字符\n"
      "select \"员工 编号\" from \"员工 表\" where \"部门 ID\"='D01';\n\n"
      "-- 53. 别名用中文\n"
      "select employee_id as 员工编号, employee_name as 员工姓名 from employees 员工表 where 员工表.dept_id='D01';\n\n"
      "-- 64. WHERE 中聚合函数非法使用\n"
      "select dept_id from employees where count(*)>5 group by dept_id;\n\n"
      "-- 69. CROSS JOIN 后带 ON（非法）\n"
      "select * from employees cross join departments on employees.dept_id=departments.department_id;\n\n"
      "-- 70. LEFT JOIN 后 WHERE 过滤右表\n"
      "select * from employees e left join departments d on e.dept_id=d.department_id where d.parent_id is null;\n\n"
      "-- 74. NOT IN 遇到 NULL 的语义陷阱\n"
      "select * from employees where dept_id not in (select parent_id from departments);\n\n"
      "-- 77. UNION 列数不匹配\n"
      "select employee_id,employee_name from employees union select department_id from departments;\n";

  const FormatOptions opts = damengOpts();
  const FormatStyle style;
  const auto r1 = cst::formatSqlPreferred(Dialect::Oracle, script31To80, style, opts);
  assert(r1.ok());
  // Ensure -- 47 unclosed quote did not poison -- 48..-- 77.
  assert(r1.sql.find("SELECT \"员工 编号\"") != std::string::npos);
  assert(r1.sql.find("SELECT employee_id AS 员工编号") != std::string::npos);
  assert(r1.sql.find(";\n\n-- 48.") != std::string::npos);
  assert(r1.sql.find(";\n\n-- 77.") != std::string::npos);
  assert(r1.sql.find("\n\n\n") == std::string::npos);
  const auto r2 = cst::formatSqlPreferred(Dialect::Oracle, r1.sql, style, opts);
  assert(r2.ok() && r2.sql == r1.sql);
}

void checkSemanticTrapLintAndQuickFix() {
  optimizer::LintOptions lintOpts;
  compiler::NameResolutionContext names;
  auto runLint = [&](const std::string &sql, Dialect d = Dialect::PostgreSQL) {
    const auto comp = compiler::compile(d, sql);
    return optimizer::lintSql(d, sql, *comp, nullptr, names, lintOpts);
  };

  // QSQL050: LEFT JOIN right-table non-NULL-preserving filter MUST warn with QuickFix;
  // anti-join `WHERE d.parent_id IS NULL` MUST NOT false-positive.
  const std::string ljSql =
      "SELECT * FROM employees e LEFT JOIN departments d ON e.dept_id = d.department_id WHERE d.parent_id = 'D00';";
  const auto ljBad = runLint(ljSql);
  assert(hasRule(ljBad, "lint.left_join_right_filter"));
  bool ljFixed = false;
  for (const auto &d : ljBad) {
    if (d.ruleId != "lint.left_join_right_filter") continue;
    assert(!d.quickFixes.empty() && d.quickFixes.front().id == "fix.left_join_to_inner_join");
    const std::string fixed = applyTextEdits(ljSql, d.quickFixes.front().edits);
    assert(fixed.find("INNER JOIN departments d") != std::string::npos);
    ljFixed = true;
  }
  assert(ljFixed);
  const auto ljAnti = runLint(
      "SELECT * FROM employees e LEFT JOIN departments d ON e.dept_id = d.department_id WHERE d.parent_id IS NULL;");
  assert(!hasRule(ljAnti, "lint.left_join_right_filter"));
  const auto ljCoalesce = runLint(
      "SELECT * FROM employees e LEFT JOIN departments d ON e.dept_id = d.department_id WHERE COALESCE(d.parent_id, 'X') = 'X';");
  assert(!hasRule(ljCoalesce, "lint.left_join_right_filter"));

  // QSQL051: Aggregate directly in WHERE MUST warn; subquery aggregate MUST NOT warn.
  const auto waBad = runLint("SELECT dept_id FROM employees WHERE count(*) > 5 GROUP BY dept_id;");
  assert(hasRule(waBad, "lint.where_aggregate_function"));
  const auto waSub = runLint(
      "SELECT dept_id FROM employees WHERE salary > (SELECT AVG(salary) FROM employees);");
  assert(!hasRule(waSub, "lint.where_aggregate_function"));

  // QSQL052: CROSS JOIN ... ON MUST warn with preferred QuickFix; plain CROSS JOIN MUST NOT warn.
  const std::string cjSql =
      "SELECT * FROM employees CROSS JOIN departments ON employees.dept_id = departments.department_id;";
  const auto cjBad = runLint(cjSql);
  assert(hasRule(cjBad, "lint.cross_join_with_on"));
  bool cjFixed = false;
  for (const auto &d : cjBad) {
    if (d.ruleId != "lint.cross_join_with_on") continue;
    assert(!d.quickFixes.empty() && d.quickFixes.front().isPreferred &&
           d.quickFixes.front().id == "fix.cross_join_to_inner_join");
    const std::string fixed = applyTextEdits(cjSql, d.quickFixes.front().edits);
    assert(fixed.find("INNER JOIN departments ON") != std::string::npos);
    cjFixed = true;
  }
  assert(cjFixed);
  const auto cjOk = runLint("SELECT * FROM employees CROSS JOIN departments;");
  assert(!hasRule(cjOk, "lint.cross_join_with_on"));

  // QSQL053: Full-width punctuation MUST warn even when syntax fails, with working Quick Fix.
  const std::string fwSql =
      "select employee_id，employee_name from employees where dept_id＝'D01'；";
  const auto fwDiags = runLint(fwSql, Dialect::Oracle);
  assert(hasRule(fwDiags, "lint.fullwidth_punctuation"));
  bool appliedFix = false;
  for (const auto &d : fwDiags) {
    if (d.ruleId != "lint.fullwidth_punctuation") continue;
    assert(!d.quickFixes.empty() && d.quickFixes.front().isPreferred);
    assert(d.quickFixes.front().id == "fix.replace_fullwidth_punctuation");
    const std::string fixed = applyTextEdits(fwSql, d.quickFixes.front().edits);
    assert(fixed == "select employee_id,employee_name from employees where dept_id='D01';");
    appliedFix = true;
  }
  assert(appliedFix);
  // Full-width punctuation INSIDE string literal or comment MUST NOT warn.
  const auto fwClean = runLint("SELECT '你好，世界＝１' FROM dual -- 注意：这里有全角，没关系；\n;");
  assert(!hasRule(fwClean, "lint.fullwidth_punctuation"));

  // Existing semantic rules covered by -- 74 and -- 77.
  assert(hasRule(runLint("SELECT * FROM employees WHERE dept_id NOT IN (SELECT parent_id FROM departments);"),
                 "lint.not_in_subquery"));
  assert(hasRule(runLint("SELECT employee_id, employee_name FROM employees UNION SELECT department_id FROM departments;"),
                 "lint.union_branch_arity_mismatch"));
}

} // namespace

int main() {
  checkCorpusPresetMatrixAndIdempotency();
  checkThreeInvariantCorpusGate();
  checkTier1DeepeningLayout();
  checkEdgeCases31To80FormattingAndIsolation();
  checkSemanticTrapLintAndQuickFix();
  std::cout << "formatter_corpus_80_test: all checks passed\n";
  return 0;
}

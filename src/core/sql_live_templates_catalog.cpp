// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_live_templates.hpp"
#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QUuid>

namespace quesail {
namespace {

SqlLiveTemplate makeTpl(const char *id,
                        const char *trigger,
                        const QString &description,
                        const char *body,
                        TemplateScopeKind scopeKind = TemplateScopeKind::Global,
                        const char *scopeKey = "",
                        TemplateTriggerKey triggerKey = TemplateTriggerKey::TabOnly,
                        bool triggerCompletionAfter = false,
                        bool statementStartOnly = false) {
    SqlLiveTemplate t;
    t.trigger = QString::fromLatin1(trigger);
    t.description = description;
    t.body = QString::fromUtf8(body);
    t.builtIn = true;
    t.id = QString::fromLatin1(id);
    t.scopeKind = scopeKind;
    t.scopeKey = QString::fromLatin1(scopeKey);
    t.triggerKey = triggerKey;
    t.enabled = true;
    t.triggerCompletionAfter = triggerCompletionAfter;
    t.statementStartOnly = statementStartOnly;
    return t;
}

QString scopeKindToString(TemplateScopeKind kind) {
    switch (kind) {
    case TemplateScopeKind::Global: return QStringLiteral("global");
    case TemplateScopeKind::DialectFamily: return QStringLiteral("family");
    case TemplateScopeKind::DatabaseKind: return QStringLiteral("dialect");
    }
    return QStringLiteral("global");
}

TemplateScopeKind scopeKindFromString(const QString &raw) {
    const QString k = raw.trimmed().toLower();
    if (k == QLatin1String("family") || k == QLatin1String("dialectfamily"))
        return TemplateScopeKind::DialectFamily;
    if (k == QLatin1String("dialect") || k == QLatin1String("databasekind"))
        return TemplateScopeKind::DatabaseKind;
    return TemplateScopeKind::Global;
}

bool endsWithCompletionClause(const QString &text) {
    const QString upper = text.toUpper();
    return upper.endsWith(QStringLiteral("FROM ")) ||
           upper.endsWith(QStringLiteral("FROM")) ||
           upper.endsWith(QStringLiteral("TABLE ")) ||
           upper.endsWith(QStringLiteral("TABLE")) ||
           upper.endsWith(QStringLiteral("JOIN ")) ||
           upper.endsWith(QStringLiteral("JOIN")) ||
           upper.endsWith(QStringLiteral("INTO ")) ||
           upper.endsWith(QStringLiteral("INTO"));
}

} // namespace

QVector<SqlLiveTemplate> builtInSqlLiveTemplates() {
    QVector<SqlLiveTemplate> list;
    const auto fam = TemplateScopeKind::DialectFamily;
    const auto dbk = TemplateScopeKind::DatabaseKind;
    const auto sp = TemplateTriggerKey::SpaceOrTab;
    const auto tab = TemplateTriggerKey::TabOnly;

    // 1. Global AutoReplace (Space or Tab)
    list.append(makeTpl("builtin.global.sf", "sf", quesail::trText(QStringLiteral("查询全表记录")),
                        "SELECT * FROM ", TemplateScopeKind::Global, "", sp, true, true));
    list.append(makeTpl("builtin.global.sd", "sd", quesail::trText(QStringLiteral("去重查询全表")),
                        "SELECT DISTINCT * FROM ", TemplateScopeKind::Global, "", sp, true, true));
    list.append(makeTpl("builtin.global.sc", "sc", quesail::trText(QStringLiteral("统计表行数")),
                        "SELECT COUNT(*) FROM ", TemplateScopeKind::Global, "", sp, true, true));
    list.append(makeTpl("builtin.global.se", "se", quesail::trText(QStringLiteral("查询全表记录（缩写）")),
                        "SELECT * FROM ", TemplateScopeKind::Global, "", sp, true, true));
    list.append(makeTpl("builtin.global.dr", "dr", quesail::trText(QStringLiteral("删除表")),
                        "DROP TABLE ", TemplateScopeKind::Global, "", sp, true, true));
    list.append(makeTpl("builtin.global.trunc", "trunc", quesail::trText(QStringLiteral("清空表数据")),
                        "TRUNCATE TABLE ", TemplateScopeKind::Global, "", sp, true, true));
    list.append(makeTpl("builtin.global.de", "de", quesail::trText(QStringLiteral("删除数据")),
                        "DELETE FROM ", TemplateScopeKind::Global, "", sp, true, true));
    list.append(makeTpl("builtin.global.w", "w", quesail::trText(QStringLiteral("WHERE 条件子句")),
                        "WHERE ", TemplateScopeKind::Global, "", sp, true, false));
    list.append(makeTpl("builtin.global.gb", "gb", quesail::trText(QStringLiteral("GROUP BY 分组子句")),
                        "GROUP BY ", TemplateScopeKind::Global, "", sp, true, false));
    list.append(makeTpl("builtin.global.ob", "ob", quesail::trText(QStringLiteral("ORDER BY 排序子句")),
                        "ORDER BY ", TemplateScopeKind::Global, "", sp, true, false));
    list.append(makeTpl("builtin.global.lj", "lj", quesail::trText(QStringLiteral("LEFT JOIN 左连接")),
                        "LEFT JOIN ", TemplateScopeKind::Global, "", sp, true, false));
    list.append(makeTpl("builtin.global.ij", "ij", quesail::trText(QStringLiteral("INNER JOIN 内连接")),
                        "INNER JOIN ", TemplateScopeKind::Global, "", sp, true, false));

    // 2. Global Live Templates (Tab only)
    list.append(makeTpl("builtin.global.sel", "sel", quesail::trText(QStringLiteral("基础 SELECT 查询")),
                        "SELECT ${1:*}\nFROM ${2:table_name}\nWHERE ${3:1 = 1};$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.selc", "selc", quesail::trText(QStringLiteral("COUNT 聚合统计")),
                        "SELECT COUNT(*) AS cnt\nFROM ${1:table_name}\nWHERE ${2:1 = 1};$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.selg", "selg", quesail::trText(QStringLiteral("GROUP BY 分组统计")),
                        "SELECT ${1:col}, COUNT(*) AS cnt\nFROM ${2:table_name}\nGROUP BY ${1:col}\nORDER BY cnt DESC;$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.ins", "ins", quesail::trText(QStringLiteral("INSERT 插入语句")),
                        "INSERT INTO ${1:table_name} (${2:col1, col2})\nVALUES (${3:val1, val2});$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.upd", "upd", quesail::trText(QStringLiteral("UPDATE 更新语句")),
                        "UPDATE ${1:table_name}\nSET ${2:col} = ${3:value}\nWHERE ${4:id = 1};$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.del", "del", quesail::trText(QStringLiteral("DELETE 删除语句")),
                        "DELETE FROM ${1:table_name}\nWHERE ${2:id = 1};$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.cte", "cte", quesail::trText(QStringLiteral("WITH CTE 公共表表达式")),
                        "WITH ${1:cte_name} AS (\n    SELECT ${2:*}\n    FROM ${3:table_name}\n)\nSELECT *\nFROM ${1:cte_name};$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.join", "join", quesail::trText(QStringLiteral("LEFT JOIN 关联查询")),
                        "SELECT ${1:a.*, b.*}\nFROM ${2:table_a} a\nLEFT JOIN ${3:table_b} b ON a.${4:id} = b.${5:a_id};$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.ctab", "ctab", quesail::trText(QStringLiteral("CREATE TABLE 建表模板")),
                        "CREATE TABLE ${1:table_name} (\n    ${2:id} BIGINT PRIMARY KEY,\n    ${3:name} VARCHAR(128) NOT NULL\n);$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.case", "case", quesail::trText(QStringLiteral("CASE WHEN 条件分支")),
                        "CASE\n    WHEN ${1:cond} THEN ${2:val1}\n    ELSE ${3:val2}\nEND$END$"));
    list.append(makeTpl("builtin.global.win", "win", quesail::trText(QStringLiteral("ROW_NUMBER 窗口函数")),
                        "ROW_NUMBER() OVER (PARTITION BY ${1:group_col} ORDER BY ${2:sort_col} ${3:DESC})$END$"));
    list.append(makeTpl("builtin.global.alt", "alt", quesail::trText(QStringLiteral("ALTER TABLE 新增列")),
                        "ALTER TABLE ${1:table_name}\nADD COLUMN ${2:col_name} ${3:VARCHAR(128)};$END$",
                        TemplateScopeKind::Global, "", tab, false, true));
    list.append(makeTpl("builtin.global.idx", "idx", quesail::trText(QStringLiteral("CREATE INDEX 创建索引")),
                        "CREATE INDEX ${1:idx_name}\nON ${2:table_name} (${3:col_name});$END$",
                        TemplateScopeKind::Global, "", tab, false, true));

    // 3. MySQL Family
    list.append(makeTpl("builtin.mysql_family.sp", "sp", quesail::trText(QStringLiteral("查看当前会话进程")),
                        "SHOW PROCESSLIST;", fam, "mysql_family", sp, false, true));
    list.append(makeTpl("builtin.mysql_family.st", "st", quesail::trText(QStringLiteral("查看当前库表列表")),
                        "SHOW TABLES;", fam, "mysql_family", sp, false, true));
    list.append(makeTpl("builtin.mysql_family.sct", "sct", quesail::trText(QStringLiteral("查看建表语句")),
                        "SHOW CREATE TABLE ", fam, "mysql_family", sp, true, true));
    list.append(makeTpl("builtin.mysql_family.lim", "lim", quesail::trText(QStringLiteral("LIMIT 分页查询")),
                        "SELECT *\nFROM ${1:table_name}\nLIMIT ${2:100};$END$", fam, "mysql_family", tab, false, true));
    list.append(makeTpl("builtin.mysql_family.ups", "ups", quesail::trText(QStringLiteral("INSERT ON DUPLICATE KEY 更新")),
                        "INSERT INTO ${1:table_name} (${2:id, name})\nVALUES (${3:1, 'val'})\nON DUPLICATE KEY UPDATE\n    ${4:name} = VALUES(${4:name});$END$",
                        fam, "mysql_family", tab, false, true));
    list.append(makeTpl("builtin.mysql_family.ctab", "ctab", quesail::trText(QStringLiteral("MySQL InnoDB 建表模板")),
                        "CREATE TABLE ${1:table_name} (\n    ${2:id} BIGINT NOT NULL AUTO_INCREMENT,\n    ${3:name} VARCHAR(128) NOT NULL DEFAULT '',\n    PRIMARY KEY (${2:id})\n) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;$END$",
                        fam, "mysql_family", tab, false, true));

    // 4. PostgreSQL Family
    list.append(makeTpl("builtin.pg_family.ex", "ex", quesail::trText(QStringLiteral("EXPLAIN 执行计划分析")),
                        "EXPLAIN (ANALYZE, BUFFERS) ", fam, "pg_family", sp, false, true));
    list.append(makeTpl("builtin.pg_family.ups", "ups", quesail::trText(QStringLiteral("INSERT ON CONFLICT 更新")),
                        "INSERT INTO ${1:table_name} (${2:id, name})\nVALUES (${3:1, 'val'})\nON CONFLICT (${2:id})\nDO UPDATE SET ${4:name} = EXCLUDED.${4:name};$END$",
                        fam, "pg_family", tab, false, true));
    list.append(makeTpl("builtin.pg_family.ret", "ret", quesail::trText(QStringLiteral("RETURNING 返回子句")),
                        "RETURNING ${1:*}$END$", fam, "pg_family", tab, false, false));
    list.append(makeTpl("builtin.pg_family.fn", "fn", quesail::trText(QStringLiteral("PL/pgSQL 函数模板")),
                        "CREATE OR REPLACE FUNCTION ${1:fn_name}(${2:p_id BIGINT})\nRETURNS ${3:VOID}\nLANGUAGE plpgsql\nAS $$\nBEGIN\n    ${4:NULL;}\nEND;\n$$;$END$",
                        fam, "pg_family", tab, false, true));
    list.append(makeTpl("builtin.pg_family.lock", "lock", quesail::trText(QStringLiteral("查看活跃会话与等待")),
                        "SELECT pid, usename, state, wait_event_type, query\nFROM pg_stat_activity\nWHERE state <> 'idle'\nORDER BY query_start;$END$",
                        fam, "pg_family", tab, false, true));
    list.append(makeTpl("builtin.pg_family.ctab", "ctab", quesail::trText(QStringLiteral("PostgreSQL Identity 建表")),
                        "CREATE TABLE ${1:table_name} (\n    ${2:id} BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,\n    ${3:name} VARCHAR(128) NOT NULL\n);$END$",
                        fam, "pg_family", tab, false, true));

    // 5. Oracle Family (Oracle / Dameng / YashanDB)
    list.append(makeTpl("builtin.oracle_family.dual", "dual", quesail::trText(QStringLiteral("DUAL 伪表查询")),
                        "SELECT ${1:1} FROM DUAL;$END$", fam, "oracle_family", sp, false, true));
    list.append(makeTpl("builtin.oracle_family.rn", "rn", quesail::trText(QStringLiteral("ROWNUM 行数限制")),
                        "WHERE ROWNUM <= ", fam, "oracle_family", sp, false, false));
    list.append(makeTpl("builtin.oracle_family.nvl", "nvl", quesail::trText(QStringLiteral("NVL 空值替换函数")),
                        "NVL(${1:col}, ${2:0})$END$", fam, "oracle_family", tab, false, false));
    list.append(makeTpl("builtin.oracle_family.mrg", "mrg", quesail::trText(QStringLiteral("MERGE INTO 合并语句")),
                        "MERGE INTO ${1:target_table} t\nUSING ${2:source_table} s\nON (t.${3:id} = s.${3:id})\nWHEN MATCHED THEN\n    UPDATE SET t.${4:col} = s.${4:col}\nWHEN NOT MATCHED THEN\n    INSERT (${3:id}, ${4:col}) VALUES (s.${3:id}, s.${4:col});$END$",
                        fam, "oracle_family", tab, false, true));
    list.append(makeTpl("builtin.oracle_family.plb", "plb", quesail::trText(QStringLiteral("PL/SQL 匿名块")),
                        "DECLARE\n    ${1:v_cnt} NUMBER := 0;\nBEGIN\n    ${2:NULL;}\nEXCEPTION\n    WHEN OTHERS THEN\n        RAISE;\nEND;$END$",
                        fam, "oracle_family", tab, false, true));
    list.append(makeTpl("builtin.oracle_family.proc", "proc", quesail::trText(QStringLiteral("创建存储过程模板")),
                        "CREATE OR REPLACE PROCEDURE ${1:proc_name} (\n    ${2:p_id IN NUMBER}\n) AS\nBEGIN\n    ${3:NULL;}\nEND ${1:proc_name};\n/$END$",
                        fam, "oracle_family", tab, false, true));
    list.append(makeTpl("builtin.oracle_family.pkg", "pkg", quesail::trText(QStringLiteral("创建程序包模板")),
                        "CREATE OR REPLACE PACKAGE ${1:pkg_name} AS\n    ${2:PROCEDURE run_task;}\nEND ${1:pkg_name};\n/$END$",
                        fam, "oracle_family", tab, false, true));
    list.append(makeTpl("builtin.oracle_family.dbms", "dbms", quesail::trText(QStringLiteral("DBMS_OUTPUT 日志输出")),
                        "DBMS_OUTPUT.PUT_LINE(${1:'debug'});$END$", fam, "oracle_family", tab, false, false));
    list.append(makeTpl("builtin.oracle_family.ctab", "ctab", quesail::trText(QStringLiteral("Oracle 风格建表模板")),
                        "CREATE TABLE ${1:table_name} (\n    ${2:id} NUMBER(19) PRIMARY KEY,\n    ${3:name} VARCHAR2(128) NOT NULL\n);$END$",
                        fam, "oracle_family", tab, false, true));

    // 6. Dameng DM8 exact dialect
    const QString dmKey = databaseKindKey(DatabaseKind::Dameng);
    list.append(makeTpl("builtin.dameng.top", "top", quesail::trText(QStringLiteral("达梦 TOP N 查询")),
                        "SELECT TOP ${1:100} *\nFROM ${2:table_name};$END$",
                        dbk, dmKey.toLatin1().constData(), tab, false, true));
    list.append(makeTpl("builtin.dameng.dm_sess", "dm_sess", quesail::trText(QStringLiteral("查看达梦活跃会话")),
                        "SELECT SESS_ID, USER_NAME, STATE, SQL_TEXT\nFROM V$SESSIONS\nWHERE STATE = 'ACTIVE';$END$",
                        dbk, dmKey.toLatin1().constData(), tab, false, true));

    // 7. SQL Server
    list.append(makeTpl("builtin.sqlserver.nolock", "nolock", quesail::trText(QStringLiteral("NOLOCK 查询提示")),
                        "WITH (NOLOCK) ", fam, "sqlserver", sp, false, false));
    list.append(makeTpl("builtin.sqlserver.top", "top", quesail::trText(QStringLiteral("TOP N 查询")),
                        "SELECT TOP ${1:100} *\nFROM ${2:table_name};$END$",
                        fam, "sqlserver", tab, false, true));
    list.append(makeTpl("builtin.sqlserver.proc", "proc", quesail::trText(QStringLiteral("SQL Server 存储过程")),
                        "CREATE OR ALTER PROCEDURE ${1:dbo.usp_name}\n    @${2:id} BIGINT\nAS\nBEGIN\n    SET NOCOUNT ON;\n    ${3:SELECT 1;}\nEND;$END$",
                        fam, "sqlserver", tab, false, true));
    list.append(makeTpl("builtin.sqlserver.ca", "ca", quesail::trText(QStringLiteral("CROSS APPLY 关联")),
                        "CROSS APPLY (\n    ${1:SELECT TOP 1 * FROM child_table c WHERE c.parent_id = p.id}\n) ${2:ca}$END$",
                        fam, "sqlserver", tab, false, false));
    list.append(makeTpl("builtin.sqlserver.ctab", "ctab", quesail::trText(QStringLiteral("SQL Server IDENTITY 建表")),
                        "CREATE TABLE ${1:dbo.table_name} (\n    ${2:id} BIGINT IDENTITY(1,1) PRIMARY KEY,\n    ${3:name} NVARCHAR(128) NOT NULL\n);$END$",
                        fam, "sqlserver", tab, false, true));

    // 8. SQLite
    list.append(makeTpl("builtin.sqlite.pg", "pg", quesail::trText(QStringLiteral("查看 SQLite 表结构")),
                        "PRAGMA table_info(${1:table_name});$END$",
                        fam, "sqlite", tab, false, true));
    list.append(makeTpl("builtin.sqlite.ups", "ups", quesail::trText(QStringLiteral("SQLite ON CONFLICT 更新")),
                        "INSERT INTO ${1:table_name} (${2:id, name})\nVALUES (${3:1, 'val'})\nON CONFLICT (${2:id})\nDO UPDATE SET ${4:name} = excluded.${4:name};$END$",
                        fam, "sqlite", tab, false, true));
    list.append(makeTpl("builtin.sqlite.ctab", "ctab", quesail::trText(QStringLiteral("SQLite 自增建表模板")),
                        "CREATE TABLE ${1:table_name} (\n    ${2:id} INTEGER PRIMARY KEY AUTOINCREMENT,\n    ${3:name} TEXT NOT NULL\n);$END$",
                        fam, "sqlite", tab, false, true));

    // 9. ClickHouse
    list.append(makeTpl("builtin.clickhouse.opt", "opt", quesail::trText(QStringLiteral("OPTIMIZE TABLE 合并分区")),
                        "OPTIMIZE TABLE ", fam, "clickhouse", sp, true, true));
    list.append(makeTpl("builtin.clickhouse.ctab", "ctab", quesail::trText(QStringLiteral("ClickHouse MergeTree 建表")),
                        "CREATE TABLE ${1:table_name} (\n    ${2:id} UInt64,\n    ${3:name} String,\n    created_at DateTime DEFAULT now()\n) ENGINE = MergeTree()\nORDER BY (${2:id});$END$",
                        fam, "clickhouse", tab, false, true));
    list.append(makeTpl("builtin.clickhouse.mt", "mt", quesail::trText(QStringLiteral("ClickHouse ALTER UPDATE 变更")),
                        "ALTER TABLE ${1:table_name}\nUPDATE ${2:col} = ${3:value}\nWHERE ${4:id = 1};$END$",
                        fam, "clickhouse", tab, false, true));

    return list;
}

QByteArray exportLiveTemplatesJson(const QVector<SqlLiveTemplate> &items) {
    QJsonArray arr;
    for (int i = 0; i < int(items.size()); ++i) {
        const auto &item = items.at(i);
        if (item.trigger.trimmed().isEmpty() || item.body.isEmpty())
            continue;
        QJsonObject obj;
        if (!item.id.trimmed().isEmpty())
            obj.insert(QStringLiteral("id"), item.id.trimmed());
        obj.insert(QStringLiteral("trigger"), item.trigger.trimmed());
        obj.insert(QStringLiteral("description"), item.description.trimmed());
        obj.insert(QStringLiteral("body"), item.body);
        obj.insert(QStringLiteral("scopeKind"), scopeKindToString(item.scopeKind));
        obj.insert(QStringLiteral("scopeKey"), item.scopeKey.trimmed());
        obj.insert(QStringLiteral("triggerKey"),
                   item.triggerKey == TemplateTriggerKey::SpaceOrTab ? QStringLiteral("space") : QStringLiteral("tab"));
        obj.insert(QStringLiteral("enabled"), item.enabled);
        obj.insert(QStringLiteral("builtIn"), item.builtIn);
        obj.insert(QStringLiteral("triggerCompletionAfter"), item.triggerCompletionAfter);
        obj.insert(QStringLiteral("statementStartOnly"), item.statementStartOnly);
        arr.append(obj);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 2);
    root.insert(QStringLiteral("templates"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

QVector<SqlLiveTemplate> importLiveTemplatesJson(const QByteArray &json, QString *errorOut) {
    QVector<SqlLiveTemplate> out;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError) {
        if (errorOut)
            *errorOut = err.errorString();
        return out;
    }
    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("templates")).toArray();
    } else {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无效的模板 JSON 格式"));
        return out;
    }
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        const QString trig = obj.value(QStringLiteral("trigger")).toString().trimmed();
        const QString body = obj.value(QStringLiteral("body")).toString();
        if (trig.isEmpty() || body.isEmpty())
            continue;
        SqlLiveTemplate t;
        t.id = obj.value(QStringLiteral("id")).toString().trimmed();
        t.trigger = trig;
        t.description = obj.value(QStringLiteral("description")).toString();
        t.body = body;
        t.scopeKind = scopeKindFromString(obj.value(QStringLiteral("scopeKind")).toString());
        t.scopeKey = obj.value(QStringLiteral("scopeKey")).toString().trimmed();
        const QString tk = obj.value(QStringLiteral("triggerKey")).toString().trimmed().toLower();
        t.triggerKey = (tk == QLatin1String("space") || tk == QLatin1String("spaceortab"))
                           ? TemplateTriggerKey::SpaceOrTab
                           : TemplateTriggerKey::TabOnly;
        t.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
        t.builtIn = obj.value(QStringLiteral("builtIn")).toBool(false);
        t.triggerCompletionAfter = obj.value(QStringLiteral("triggerCompletionAfter")).toBool(false);
        t.statementStartOnly = obj.value(QStringLiteral("statementStartOnly")).toBool(false);
        if (t.id.isEmpty())
            t.id = QStringLiteral("user.") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        out.append(t);
    }
    return out;
}

QVector<SqlLiveTemplate> importAutoReplaceTxt(const QString &text,
                                              TemplateScopeKind scopeKind,
                                              const QString &scopeKey) {
    QVector<SqlLiveTemplate> out;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        QString line = lines.at(i);
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() ||
            trimmed.startsWith(QLatin1Char('#')) ||
            trimmed.startsWith(QStringLiteral("//")) ||
            trimmed.startsWith(QStringLiteral("--")) ||
            trimmed.startsWith(QLatin1Char(';'))) {
            continue;
        }
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString trig = line.left(eq).trimmed();
        QString body = line.mid(eq + 1);
        if (trig.isEmpty() || body.isEmpty())
            continue;
        body.replace(QStringLiteral("\\r\\n"), QStringLiteral("\n"));
        body.replace(QStringLiteral("\\n"), QStringLiteral("\n"));
        body.replace(QStringLiteral("\\t"), QStringLiteral("    "));

        SqlLiveTemplate t;
        t.id = QStringLiteral("user.") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        t.trigger = trig;
        t.description = quesail::trText(QStringLiteral("导入自 AutoReplace.txt"));
        t.body = body;
        t.builtIn = false;
        t.scopeKind = scopeKind;
        t.scopeKey = scopeKey.trimmed();
        t.triggerKey = TemplateTriggerKey::SpaceOrTab;
        t.enabled = true;
        t.triggerCompletionAfter = endsWithCompletionClause(body);
        t.statementStartOnly = false;
        out.append(t);
    }
    return out;
}

QString exportAutoReplaceTxt(const QVector<SqlLiveTemplate> &items) {
    QStringList lines;
    lines << QStringLiteral("# Quesail AutoReplace export (compatible with PL/SQL Developer AutoReplace.txt)");
    for (int i = 0; i < int(items.size()); ++i) {
        const auto &t = items.at(i);
        if (!t.enabled || t.trigger.trimmed().isEmpty() || t.body.isEmpty())
            continue;
        QString body = t.body;
        body.replace(QStringLiteral("\r\n"), QStringLiteral("\\n"));
        body.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
        lines << QStringLiteral("%1=%2").arg(t.trigger.trimmed(), body);
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

} // namespace quesail

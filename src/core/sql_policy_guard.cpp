#include "quesail/sql_policy_guard.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/sql.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>

#include <algorithm>

namespace quesail {
namespace {

constexpr int kPolicySchemaVersion = 1;
constexpr int kMaxPreviewChars = 160;
constexpr int kMaxBatchLimit = 10000;

int actionSeverityRank(SqlPolicyAction action) {
    switch (action) {
    case SqlPolicyAction::Allow: return 0;
    case SqlPolicyAction::Warn: return 1;
    case SqlPolicyAction::RequireRollbackPlan: return 2;
    case SqlPolicyAction::Block: return 3;
    }
    return 0;
}

SqlPolicyAction actionForEnvironment(const SqlPolicyRule &rule, ConnectionEnvironment env) {
    switch (env) {
    case ConnectionEnvironment::Production:
        return rule.productionAction;
    case ConnectionEnvironment::Staging:
        return rule.stagingAction;
    case ConnectionEnvironment::Development:
    case ConnectionEnvironment::Testing:
    case ConnectionEnvironment::Unspecified:
        return rule.devAction;
    }
    return rule.devAction;
}

const SqlPolicyRule *findRule(const SqlPolicyRuleSet &ruleSet, const QString &ruleId) {
    for (const auto &rule : ruleSet.rules) {
        if (rule.id == ruleId)
            return &rule;
    }
    return nullptr;
}

QString compactStatementPreview(const QString &stmt) {
    QString s = stmt;
    s.replace(QLatin1Char('\r'), QLatin1Char(' '));
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    s = s.simplified();
    if (s.size() <= kMaxPreviewChars)
        return s;
    return s.left(kMaxPreviewChars) + QStringLiteral("...");
}

int lineNumberAtOffset(const QByteArray &utf8, std::size_t byteOffset) {
    int line = 1;
    const int limit = static_cast<int>(std::min<std::size_t>(byteOffset, static_cast<std::size_t>(utf8.size())));
    for (int i = 0; i < limit; ++i) {
        if (utf8.at(i) == '\n')
            ++line;
    }
    return line;
}

struct LexedToken {
    sql::TokenKind kind = sql::TokenKind::Word;
    std::size_t begin = 0;
    std::size_t end = 0;
    QString text;
    QString upper;
};

QVector<LexedToken> lexNonCommentTokens(const QByteArray &utf8, sql::Dialect dialect) {
    QVector<LexedToken> out;
    const std::string_view sv(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    const auto lexed = sql::lex(sv, dialect);
    out.reserve(static_cast<int>(lexed.tokens.size()));
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        LexedToken item;
        item.kind = tok.kind;
        item.begin = tok.begin;
        item.end = tok.end;
        item.text = QString::fromUtf8(utf8.constData() + tok.begin,
                                      static_cast<int>(tok.end - tok.begin));
        item.upper = item.text.toUpper();
        out.append(std::move(item));
    }
    return out;
}

QString unquoteIdentifierToken(const QString &raw) {
    QString s = raw.trimmed();
    if (s.size() >= 2) {
        if ((s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"'))) ||
            (s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`')))) {
            QString inner = s.mid(1, s.size() - 2);
            const QString q = s.left(1);
            inner.replace(q + q, q);
            return inner;
        }
        if (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))) {
            QString inner = s.mid(1, s.size() - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return s;
}

bool isWriteLeadingKeyword(const QString &upperWord) {
    static const QSet<QString> writeVerbs{
        QStringLiteral("INSERT"),
        QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"),
        QStringLiteral("MERGE"),
        QStringLiteral("REPLACE"),
        QStringLiteral("UPSERT"),
        QStringLiteral("CREATE"),
        QStringLiteral("ALTER"),
        QStringLiteral("DROP"),
        QStringLiteral("TRUNCATE"),
        QStringLiteral("RENAME"),
        QStringLiteral("GRANT"),
        QStringLiteral("REVOKE"),
    };
    return writeVerbs.contains(upperWord);
}

bool hasTopLevelWhereKeyword(const QVector<LexedToken> &tokens) {
    int depth = 0;
    for (const auto &t : tokens) {
        if (t.text == QLatin1String("(")) {
            ++depth;
        } else if (t.text == QLatin1String(")") && depth > 0) {
            --depth;
        } else if (depth == 0 && t.kind == sql::TokenKind::Word && t.upper == QLatin1String("WHERE")) {
            return true;
        }
    }
    return false;
}

QString leadingOperation(const QVector<LexedToken> &tokens) {
    if (tokens.isEmpty())
        return {};
    if (tokens.first().kind == sql::TokenKind::Word)
        return tokens.first().upper;
    return {};
}

bool isAlterTableStatement(const QVector<LexedToken> &tokens) {
    if (tokens.size() < 2)
        return false;
    if (tokens.at(0).kind != sql::TokenKind::Word || tokens.at(0).upper != QLatin1String("ALTER"))
        return false;
    for (int i = 1; i < qMin(tokens.size(), 5); ++i) {
        if (tokens.at(i).kind == sql::TokenKind::Word && tokens.at(i).upper == QLatin1String("TABLE"))
            return true;
    }
    return false;
}

QString quoteQualifiedParts(const QStringList &parts, DatabaseKind kind) {
    QStringList quoted;
    quoted.reserve(parts.size());
    for (const QString &p : parts) {
        if (!p.isEmpty())
            quoted.append(quoteIdentifier(p, kind));
    }
    return quoted.join(QLatin1Char('.'));
}

QString buildBackupTableName(const QStringList &tableParts, const QString &schemaOverride, DatabaseKind kind) {
    if (tableParts.isEmpty())
        return {};
    QStringList parts = tableParts;
    if (parts.size() == 1 && !schemaOverride.trimmed().isEmpty())
        parts.prepend(schemaOverride.trimmed());
    QString baseName = parts.last();
    if (baseName.size() > 96)
        baseName = baseName.left(96);
    parts.last() = baseName + QStringLiteral("_bak_prechange");
    return quoteQualifiedParts(parts, kind);
}

QStringList parseTablePartsFromTokens(const QVector<LexedToken> &tokens, int startIdx, int endIdx, bool *multiPartOk) {
    if (multiPartOk)
        *multiPartOk = false;
    if (startIdx >= endIdx || startIdx < 0 || endIdx > tokens.size())
        return {};

    QStringList parts;
    int i = startIdx;
    while (i < endIdx) {
        const auto &tok = tokens.at(i);
        if (tok.kind == sql::TokenKind::Word || tok.kind == sql::TokenKind::Identifier) {
            parts.append(unquoteIdentifierToken(tok.text));
            ++i;
            if (i < endIdx && tokens.at(i).text == QLatin1String(".")) {
                ++i;
                continue;
            }
            break;
        }
        break;
    }
    if (parts.isEmpty() || parts.size() > 3)
        return {};
    // Reject trailing alias/extra multi-table tokens only when not an expected alias;
    // callers check for JOIN/comma separately.
    if (multiPartOk)
        *multiPartOk = true;
    return parts;
}

QString sliceUtf8(const QByteArray &utf8, std::size_t begin, std::size_t end) {
    if (end <= begin || end > static_cast<std::size_t>(utf8.size()))
        return {};
    return QString::fromUtf8(utf8.constData() + begin, static_cast<int>(end - begin)).trimmed();
}

QStringList extractSetColumns(const QVector<LexedToken> &tokens, int setIdx, int endIdx) {
    QStringList cols;
    int depth = 0;
    bool expectColumn = true;
    for (int i = setIdx + 1; i < endIdx; ++i) {
        const auto &t = tokens.at(i);
        if (t.text == QLatin1String("(")) {
            ++depth;
            continue;
        }
        if (t.text == QLatin1String(")") && depth > 0) {
            --depth;
            continue;
        }
        if (depth != 0)
            continue;

        if (t.text == QLatin1String(",")) {
            expectColumn = true;
            continue;
        }
        if (expectColumn && (t.kind == sql::TokenKind::Word || t.kind == sql::TokenKind::Identifier)) {
            // Handle qualified column like t.col = ...
            QString colName = unquoteIdentifierToken(t.text);
            if (i + 2 < endIdx && tokens.at(i + 1).text == QLatin1String(".") &&
                (tokens.at(i + 2).kind == sql::TokenKind::Word ||
                 tokens.at(i + 2).kind == sql::TokenKind::Identifier)) {
                colName = unquoteIdentifierToken(tokens.at(i + 2).text);
                i += 2;
            }
            if (!colName.isEmpty() && !cols.contains(colName))
                cols.append(colName);
            expectColumn = false;
        }
    }
    return cols;
}

QString buildCreateBackupSql(DatabaseKind kind,
                             const QString &backupTable,
                             const QString &targetTable,
                             const QString &whereClause) {
    const QString filter = whereClause.isEmpty() ? QString() : QStringLiteral(" WHERE %1").arg(whereClause);
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT * INTO %1 FROM %2%3;").arg(backupTable, targetTable, filter);
    return QStringLiteral("CREATE TABLE %1 AS SELECT * FROM %2%3;").arg(backupTable, targetTable, filter);
}

QString buildUpdateRollbackSql(DatabaseKind kind,
                               const QString &targetTable,
                               const QString &backupTable,
                               const QStringList &assignedCols) {
    const QString pkCol = quoteIdentifier(QStringLiteral("id"), kind);
    QStringList targetCols = assignedCols;
    if (targetCols.isEmpty())
        targetCols.append(QStringLiteral("col1"));

    const QString pkHint = quesail::trText(QStringLiteral("请将关联键 %1 替换为目标表的实际主键或唯一键列")).arg(pkCol);

    if (isMySqlFamily(kind)) {
        QStringList setClauses;
        for (const QString &col : targetCols) {
            const QString qCol = quoteIdentifier(col, kind);
            setClauses.append(QStringLiteral("t.%1 = b.%1").arg(qCol));
        }
        return QStringLiteral(
                   "-- %1\n"
                   "UPDATE %2 AS t\n"
                   "INNER JOIN %3 AS b ON t.%4 = b.%4\n"
                   "SET %5;")
            .arg(pkHint, targetTable, backupTable, pkCol, setClauses.join(QStringLiteral(", ")));
    }

    if (kind == DatabaseKind::SQLServer) {
        QStringList setClauses;
        for (const QString &col : targetCols) {
            const QString qCol = quoteIdentifier(col, kind);
            setClauses.append(QStringLiteral("t.%1 = b.%1").arg(qCol));
        }
        return QStringLiteral(
                   "-- %1\n"
                   "UPDATE t\n"
                   "SET %5\n"
                   "FROM %2 AS t\n"
                   "INNER JOIN %3 AS b ON t.%4 = b.%4;")
            .arg(pkHint, targetTable, backupTable, pkCol, setClauses.join(QStringLiteral(", ")));
    }

    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb) {
        QStringList setClauses;
        for (const QString &col : targetCols) {
            const QString qCol = quoteIdentifier(col, kind);
            setClauses.append(QStringLiteral("t.%1 = b.%1").arg(qCol));
        }
        return QStringLiteral(
                   "-- %1\n"
                   "MERGE INTO %2 t\n"
                   "USING %3 b ON (t.%4 = b.%4)\n"
                   "WHEN MATCHED THEN UPDATE SET %5;")
            .arg(pkHint, targetTable, backupTable, pkCol, setClauses.join(QStringLiteral(", ")));
    }

    // PostgreSQL / SQLite / OpenGauss / Kingbase / DuckDB
    QStringList setClauses;
    for (const QString &col : targetCols) {
        const QString qCol = quoteIdentifier(col, kind);
        setClauses.append(QStringLiteral("%1 = b.%1").arg(qCol));
    }
    return QStringLiteral(
               "-- %1\n"
               "UPDATE %2 AS t\n"
               "SET %5\n"
               "FROM %3 AS b\n"
               "WHERE t.%4 = b.%4;")
        .arg(pkHint, targetTable, backupTable, pkCol, setClauses.join(QStringLiteral(", ")));
}

} // namespace

QString sqlPolicyActionKey(SqlPolicyAction action) {
    switch (action) {
    case SqlPolicyAction::Allow: return QStringLiteral("allow");
    case SqlPolicyAction::Warn: return QStringLiteral("warn");
    case SqlPolicyAction::RequireRollbackPlan: return QStringLiteral("require_rollback_plan");
    case SqlPolicyAction::Block: return QStringLiteral("block");
    }
    return QStringLiteral("allow");
}

QString sqlPolicyActionLabel(SqlPolicyAction action) {
    switch (action) {
    case SqlPolicyAction::Allow: return quesail::trText(QStringLiteral("放行"));
    case SqlPolicyAction::Warn: return quesail::trText(QStringLiteral("警告"));
    case SqlPolicyAction::RequireRollbackPlan: return quesail::trText(QStringLiteral("需回滚预案"));
    case SqlPolicyAction::Block: return quesail::trText(QStringLiteral("拦截"));
    }
    return quesail::trText(QStringLiteral("放行"));
}

SqlPolicyAction sqlPolicyActionFromKey(const QString &key, bool *ok) {
    if (ok)
        *ok = true;
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("allow"))
        return SqlPolicyAction::Allow;
    if (k == QLatin1String("warn"))
        return SqlPolicyAction::Warn;
    if (k == QLatin1String("require_rollback_plan") || k == QLatin1String("requirerollbackplan"))
        return SqlPolicyAction::RequireRollbackPlan;
    if (k == QLatin1String("block"))
        return SqlPolicyAction::Block;
    if (ok)
        *ok = false;
    return SqlPolicyAction::Allow;
}

SqlPolicyRuleSet defaultEnterpriseSqlPolicyRuleSet() {
    SqlPolicyRuleSet ruleSet;
    ruleSet.name = quesail::trText(QStringLiteral("企业默认 SQL 防呆策略"));
    ruleSet.maxWriteStatementsPerRun = 50;
    ruleSet.rules = {
        {QStringLiteral("drop_object"),
         quesail::trText(QStringLiteral("禁止或拦截 DROP 对象")),
         true,
         SqlPolicyAction::Block,
         SqlPolicyAction::RequireRollbackPlan,
         SqlPolicyAction::Warn},
        {QStringLiteral("truncate_table"),
         quesail::trText(QStringLiteral("禁止或拦截 TRUNCATE 清表")),
         true,
         SqlPolicyAction::Block,
         SqlPolicyAction::RequireRollbackPlan,
         SqlPolicyAction::Warn},
        {QStringLiteral("delete_without_where"),
         quesail::trText(QStringLiteral("禁止无 WHERE 或恒真条件 DELETE")),
         true,
         SqlPolicyAction::Block,
         SqlPolicyAction::RequireRollbackPlan,
         SqlPolicyAction::Warn},
        {QStringLiteral("update_without_where"),
         quesail::trText(QStringLiteral("禁止无 WHERE 或恒真条件 UPDATE")),
         true,
         SqlPolicyAction::Block,
         SqlPolicyAction::RequireRollbackPlan,
         SqlPolicyAction::Warn},
        {QStringLiteral("alter_table_ddl"),
         quesail::trText(QStringLiteral("拦截 ALTER TABLE 结构变更")),
         true,
         SqlPolicyAction::RequireRollbackPlan,
         SqlPolicyAction::RequireRollbackPlan,
         SqlPolicyAction::Warn},
        {QStringLiteral("multi_write_batch"),
         quesail::trText(QStringLiteral("限制单次批量写入语句数量")),
         true,
         SqlPolicyAction::Block,
         SqlPolicyAction::RequireRollbackPlan,
         SqlPolicyAction::Warn},
    };
    return ruleSet;
}

QJsonObject serializeSqlPolicyRuleSet(const SqlPolicyRuleSet &ruleSet) {
    QJsonArray rulesArr;
    for (const auto &rule : ruleSet.rules) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), rule.id);
        obj.insert(QStringLiteral("title"), rule.title);
        obj.insert(QStringLiteral("enabled"), rule.enabled);
        obj.insert(QStringLiteral("productionAction"), sqlPolicyActionKey(rule.productionAction));
        obj.insert(QStringLiteral("stagingAction"), sqlPolicyActionKey(rule.stagingAction));
        obj.insert(QStringLiteral("devAction"), sqlPolicyActionKey(rule.devAction));
        rulesArr.append(obj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("version"), kPolicySchemaVersion);
    root.insert(QStringLiteral("name"), ruleSet.name);
    root.insert(QStringLiteral("maxWriteStatementsPerRun"), ruleSet.maxWriteStatementsPerRun);
    root.insert(QStringLiteral("rules"), rulesArr);
    return root;
}

SqlPolicyRuleSet parseSqlPolicyRuleSet(const QJsonObject &obj, QString *error) {
    if (error)
        error->clear();

    if (!obj.contains(QStringLiteral("rules")) || !obj.value(QStringLiteral("rules")).isArray()) {
        if (error)
            *error = quesail::trText(QStringLiteral("策略 JSON 缺少有效的 rules 数组"));
        return {};
    }

    SqlPolicyRuleSet out;
    out.name = obj.value(QStringLiteral("name")).toString().trimmed();
    if (out.name.isEmpty())
        out.name = quesail::trText(QStringLiteral("自定义 SQL 防呆策略"));

    if (obj.contains(QStringLiteral("maxWriteStatementsPerRun"))) {
        const int maxWrites = obj.value(QStringLiteral("maxWriteStatementsPerRun")).toInt(-1);
        if (maxWrites <= 0 || maxWrites > kMaxBatchLimit) {
            if (error)
                *error = quesail::trText(QStringLiteral("maxWriteStatementsPerRun 必须在 1 到 %1 之间")).arg(kMaxBatchLimit);
            return {};
        }
        out.maxWriteStatementsPerRun = maxWrites;
    }

    const QJsonArray arr = obj.value(QStringLiteral("rules")).toArray();
    for (int i = 0; i < arr.size(); ++i) {
        if (!arr.at(i).isObject()) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 条策略规则格式无效")).arg(i + 1);
            return {};
        }
        const QJsonObject item = arr.at(i).toObject();
        SqlPolicyRule rule;
        rule.id = item.value(QStringLiteral("id")).toString().trimmed();
        if (rule.id.isEmpty()) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 条策略规则缺少 id")).arg(i + 1);
            return {};
        }
        rule.title = item.value(QStringLiteral("title")).toString().trimmed();
        if (rule.title.isEmpty())
            rule.title = rule.id;
        rule.enabled = item.value(QStringLiteral("enabled")).toBool(true);

        bool ok = false;
        rule.productionAction = sqlPolicyActionFromKey(
            item.value(QStringLiteral("productionAction")).toString(QStringLiteral("block")), &ok);
        if (!ok) {
            if (error)
                *error = quesail::trText(QStringLiteral("规则 %1 的 productionAction 无效")).arg(rule.id);
            return {};
        }
        rule.stagingAction = sqlPolicyActionFromKey(
            item.value(QStringLiteral("stagingAction")).toString(QStringLiteral("require_rollback_plan")), &ok);
        if (!ok) {
            if (error)
                *error = quesail::trText(QStringLiteral("规则 %1 的 stagingAction 无效")).arg(rule.id);
            return {};
        }
        rule.devAction = sqlPolicyActionFromKey(
            item.value(QStringLiteral("devAction")).toString(QStringLiteral("warn")), &ok);
        if (!ok) {
            if (error)
                *error = quesail::trText(QStringLiteral("规则 %1 的 devAction 无效")).arg(rule.id);
            return {};
        }
        out.rules.append(std::move(rule));
    }

    return out;
}

bool loadSqlPolicyRuleSetFile(const QString &path, SqlPolicyRuleSet &out, QString *error) {
    if (error)
        error->clear();

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法打开策略文件: %1")).arg(file.errorString());
        return false;
    }

    const QByteArray bytes = file.readAll();
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = quesail::trText(QStringLiteral("解析策略 JSON 失败: %1"))
                         .arg(parseError.error != QJsonParseError::NoError
                                  ? parseError.errorString()
                                  : quesail::trText(QStringLiteral("根节点必须是 JSON 对象")));
        }
        return false;
    }

    QString schemaErr;
    SqlPolicyRuleSet parsed = parseSqlPolicyRuleSet(doc.object(), &schemaErr);
    if (!schemaErr.isEmpty()) {
        if (error)
            *error = schemaErr;
        return false;
    }

    out = std::move(parsed);
    return true;
}

bool saveSqlPolicyRuleSetFile(const QString &path, const SqlPolicyRuleSet &rules, QString *error) {
    if (error)
        error->clear();

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法写入策略文件: %1")).arg(file.errorString());
        return false;
    }

    const QJsonDocument doc(serializeSqlPolicyRuleSet(rules));
    const QByteArray json = doc.toJson(QJsonDocument::Indented);
    if (file.write(json) != json.size() || !file.commit()) {
        if (error)
            *error = quesail::trText(QStringLiteral("保存策略文件失败: %1")).arg(file.errorString());
        return false;
    }
    return true;
}

SqlPolicyEvaluation evaluateSqlPolicy(DatabaseKind kind,
                                      ConnectionEnvironment env,
                                      const QString &sql,
                                      const SqlPolicyRuleSet &ruleSet) {
    SqlPolicyEvaluation eval;
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty()) {
        eval.summary = quesail::trText(QStringLiteral("无待评估 SQL 语句"));
        return eval;
    }

    const sql::Dialect dialect = scriptDialect(kind);
    const QByteArray utf8 = sql.toUtf8();
    const std::string_view fullView(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    const auto spans = sql::splitStatements(fullView, dialect);

    QuerySafetyPolicy safetyPolicy;
    safetyPolicy.enabled = true;
    safetyPolicy.confirm = true;
    safetyPolicy.warnings = true;
    safetyPolicy.ddlGuard = DdlGuardMode::Confirm;

    int writeCount = 0;
    bool batchViolationRecorded = false;

    auto recordViolation = [&](int stmtIndex, int line, const QString &ruleId,
                               const QString &preview, const QString &reason) {
        const SqlPolicyRule *rule = findRule(ruleSet, ruleId);
        if (!rule || !rule->enabled)
            return;
        const SqlPolicyAction action = actionForEnvironment(*rule, env);
        if (action == SqlPolicyAction::Allow)
            return;

        SqlPolicyViolation v;
        v.statementIndex = stmtIndex;
        v.line = line;
        v.ruleId = ruleId;
        v.statementPreview = preview;
        v.reason = reason;
        v.action = action;
        eval.violations.append(std::move(v));

        if (actionSeverityRank(action) > actionSeverityRank(eval.effectiveAction))
            eval.effectiveAction = action;
        if (action == SqlPolicyAction::RequireRollbackPlan)
            eval.requiresRollbackPlan = true;
    };

    for (int idx = 0; idx < static_cast<int>(spans.size()); ++idx) {
        const auto &span = spans[static_cast<std::size_t>(idx)];
        const sql::Dialect stmtDialect = sql::statementLexicalDialect(dialect, span);
        const std::string_view stmtView = sql::statementSource(fullView, span, stmtDialect);
        const QString stmtText = QString::fromUtf8(stmtView.data(), static_cast<int>(stmtView.size())).trimmed();
        if (stmtText.isEmpty())
            continue;

        const QByteArray stmtUtf8 = stmtText.toUtf8();
        const QVector<LexedToken> tokens = lexNonCommentTokens(stmtUtf8, stmtDialect);
        if (tokens.isEmpty())
            continue;

        const int line = lineNumberAtOffset(utf8, span.begin);
        const QString preview = compactStatementPreview(stmtText);
        const QString op = leadingOperation(tokens);

        if (isWriteLeadingKeyword(op)) {
            ++writeCount;
            if (!batchViolationRecorded && ruleSet.maxWriteStatementsPerRun > 0 &&
                writeCount > ruleSet.maxWriteStatementsPerRun) {
                batchViolationRecorded = true;
                recordViolation(idx, line, QStringLiteral("multi_write_batch"), preview,
                                quesail::trText(QStringLiteral("单次执行包含超过 %1 条写入语句"))
                                    .arg(ruleSet.maxWriteStatementsPerRun));
            }
        }

        if (op == QLatin1String("DROP")) {
            recordViolation(idx, line, QStringLiteral("drop_object"), preview,
                            quesail::trText(QStringLiteral("检测到 DROP 高危对象删除语句")));
            continue;
        }

        if (op == QLatin1String("TRUNCATE")) {
            recordViolation(idx, line, QStringLiteral("truncate_table"), preview,
                            quesail::trText(QStringLiteral("检测到 TRUNCATE 全表清空语句")));
            continue;
        }

        if (isAlterTableStatement(tokens)) {
            recordViolation(idx, line, QStringLiteral("alter_table_ddl"), preview,
                            quesail::trText(QStringLiteral("检测到 ALTER TABLE 表结构变更语句")));
            continue;
        }

        if (op == QLatin1String("DELETE") || op == QLatin1String("UPDATE")) {
            const auto findings = inspectQuerySafety(kind, stmtText, safetyPolicy, {}, stmtDialect);
            bool hasUnfiltered = false;
            bool hasAlwaysTrue = false;
            for (const auto &f : findings) {
                if (f.risk == QueryRisk::NoFilter)
                    hasUnfiltered = true;
                else if (f.risk == QueryRisk::AlwaysTrue)
                    hasAlwaysTrue = true;
            }
            if (!hasUnfiltered && !hasAlwaysTrue && !hasTopLevelWhereKeyword(tokens))
                hasUnfiltered = true;

            if (hasUnfiltered || hasAlwaysTrue) {
                const QString ruleId = (op == QLatin1String("DELETE"))
                                           ? QStringLiteral("delete_without_where")
                                           : QStringLiteral("update_without_where");
                const QString reason = hasAlwaysTrue
                    ? quesail::trText(QStringLiteral("%1 语句包含恒真 WHERE 条件，将全表生效")).arg(op)
                    : quesail::trText(QStringLiteral("%1 语句缺少 WHERE 条件，将影响全表数据")).arg(op);
                recordViolation(idx, line, ruleId, preview, reason);
            }
        }
    }

    eval.allowed = (eval.effectiveAction != SqlPolicyAction::Block);

    if (eval.violations.isEmpty()) {
        eval.summary = quesail::trText(QStringLiteral("策略检查通过（%1 环境，未发现违规语句）"))
                           .arg(connectionEnvironmentLabel(env));
    } else {
        eval.summary = quesail::trText(QStringLiteral("%1 环境命中 %2 条策略规则，最终动作: %3"))
                           .arg(connectionEnvironmentLabel(env))
                           .arg(eval.violations.size())
                           .arg(sqlPolicyActionLabel(eval.effectiveAction));
    }
    return eval;
}

PreChangeRollbackPlan buildPreChangeRollbackPlan(DatabaseKind kind,
                                                 const QString &schema,
                                                 const QString &sql) {
    PreChangeRollbackPlan plan;
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty()) {
        plan.warnings.append(quesail::trText(QStringLiteral("请输入单条 SQL 语句后再生成回滚预案。")));
        return plan;
    }

    const sql::Dialect dialect = scriptDialect(kind);
    const QByteArray utf8 = trimmed.toUtf8();
    const std::string_view fullView(utf8.constData(), static_cast<std::size_t>(utf8.size()));
    const auto spans = sql::splitStatements(fullView, dialect);

    int nonEmptyCount = 0;
    sql::StatementSpan targetSpan{};
    for (const auto &sp : spans) {
        const auto view = sql::statementSource(fullView, sp, sql::statementLexicalDialect(dialect, sp));
        if (!QString::fromUtf8(view.data(), static_cast<int>(view.size())).trimmed().isEmpty()) {
            ++nonEmptyCount;
            targetSpan = sp;
        }
    }
    if (nonEmptyCount != 1) {
        plan.warnings.append(quesail::trText(QStringLiteral("回滚演练每次仅支持解析单条 DML/DDL 语句。")));
        return plan;
    }

    const sql::Dialect stmtDialect = sql::statementLexicalDialect(dialect, targetSpan);
    const std::string_view stmtView = sql::statementSource(fullView, targetSpan, stmtDialect);
    const QByteArray stmtUtf8(stmtView.data(), static_cast<int>(stmtView.size()));
    const QVector<LexedToken> tokens = lexNonCommentTokens(stmtUtf8, stmtDialect);
    if (tokens.isEmpty()) {
        plan.warnings.append(quesail::trText(QStringLiteral("未能识别有效的 SQL 语句词法结构。")));
        return plan;
    }

    // Strip trailing semicolon token if present for cleaner clause slicing.
    int tokEnd = tokens.size();
    if (tokEnd > 0 && tokens.at(tokEnd - 1).text == QLatin1String(";"))
        --tokEnd;
    if (tokEnd <= 0)
        return plan;

    const QString op = tokens.at(0).upper;
    if (op == QLatin1String("DELETE")) {
        int idx = 1;
        if (idx < tokEnd && tokens.at(idx).kind == sql::TokenKind::Word &&
            tokens.at(idx).upper == QLatin1String("FROM")) {
            ++idx;
        }
        int whereIdx = -1;
        int clauseStop = tokEnd;
        int depth = 0;
        for (int i = idx; i < tokEnd; ++i) {
            const auto &t = tokens.at(i);
            if (t.text == QLatin1String("(")) {
                ++depth;
                continue;
            }
            if (t.text == QLatin1String(")") && depth > 0) {
                --depth;
                continue;
            }
            if (depth != 0)
                continue;
            if (t.kind == sql::TokenKind::Word && t.upper == QLatin1String("WHERE")) {
                whereIdx = i;
                clauseStop = i;
                break;
            }
            if ((t.kind == sql::TokenKind::Word &&
                 (t.upper == QLatin1String("USING") || t.upper == QLatin1String("JOIN"))) ||
                t.text == QLatin1String(",")) {
                plan.warnings.append(quesail::trText(QStringLiteral("暂不支持多表联合 DELETE 的自动回滚脚本生成。")));
                return plan;
            }
            if (t.kind == sql::TokenKind::Word &&
                (t.upper == QLatin1String("ORDER") || t.upper == QLatin1String("LIMIT") ||
                 t.upper == QLatin1String("RETURNING"))) {
                clauseStop = i;
                break;
            }
        }

        const QStringList tableParts = parseTablePartsFromTokens(tokens, idx, clauseStop, nullptr);
        if (tableParts.isEmpty()) {
            plan.warnings.append(quesail::trText(QStringLiteral("未能定位 DELETE 语句的目标表名。")));
            return plan;
        }

        QStringList qualifiedParts = tableParts;
        if (qualifiedParts.size() == 1 && !schema.trimmed().isEmpty())
            qualifiedParts.prepend(schema.trimmed());
        const QString qTarget = quoteQualifiedParts(qualifiedParts, kind);
        const QString qBackup = buildBackupTableName(tableParts, schema, kind);

        QString whereClause;
        if (whereIdx >= 0 && whereIdx + 1 < tokEnd) {
            int whereEnd = tokEnd;
            depth = 0;
            for (int i = whereIdx + 1; i < tokEnd; ++i) {
                const auto &t = tokens.at(i);
                if (t.text == QLatin1String("(")) ++depth;
                else if (t.text == QLatin1String(")") && depth > 0) --depth;
                else if (depth == 0 && t.kind == sql::TokenKind::Word &&
                         (t.upper == QLatin1String("ORDER") || t.upper == QLatin1String("LIMIT") ||
                          t.upper == QLatin1String("RETURNING") || t.upper == QLatin1String("OUTPUT"))) {
                    whereEnd = i;
                    break;
                }
            }
            if (whereEnd > whereIdx + 1) {
                whereClause = sliceUtf8(stmtUtf8, tokens.at(whereIdx + 1).begin, tokens.at(whereEnd - 1).end);
            }
        }

        plan.supported = true;
        plan.reversible = true;
        plan.operation = QStringLiteral("DELETE");
        plan.targetTable = qTarget;
        plan.snapshotBackupSql = buildCreateBackupSql(kind, qBackup, qTarget, whereClause);
        plan.affectedPreviewSql = whereClause.isEmpty()
            ? QStringLiteral("SELECT * FROM %1;").arg(qTarget)
            : QStringLiteral("SELECT * FROM %1 WHERE %2;").arg(qTarget, whereClause);
        plan.rollbackSql = QStringLiteral("INSERT INTO %1\nSELECT * FROM %2;").arg(qTarget, qBackup);
        if (whereClause.isEmpty()) {
            plan.warnings.append(quesail::trText(QStringLiteral("该 DELETE 语句缺少 WHERE 条件，将删除整张表所有行，请先核对影响范围。")));
        }
        return plan;
    }

    if (op == QLatin1String("UPDATE")) {
        int setIdx = -1;
        int whereIdx = -1;
        int depth = 0;
        for (int i = 1; i < tokEnd; ++i) {
            const auto &t = tokens.at(i);
            if (t.text == QLatin1String("(")) {
                ++depth;
                continue;
            }
            if (t.text == QLatin1String(")") && depth > 0) {
                --depth;
                continue;
            }
            if (depth != 0)
                continue;
            if (setIdx < 0) {
                if ((t.kind == sql::TokenKind::Word &&
                     (t.upper == QLatin1String("JOIN") || t.upper == QLatin1String("FROM"))) ||
                    t.text == QLatin1String(",")) {
                    plan.warnings.append(quesail::trText(QStringLiteral("暂不支持多表联合 UPDATE 的自动回滚脚本生成。")));
                    return plan;
                }
                if (t.kind == sql::TokenKind::Word && t.upper == QLatin1String("SET"))
                    setIdx = i;
            } else {
                if (t.kind == sql::TokenKind::Word &&
                    (t.upper == QLatin1String("FROM") || t.upper == QLatin1String("JOIN"))) {
                    plan.warnings.append(quesail::trText(QStringLiteral("暂不支持多表联合 UPDATE 的自动回滚脚本生成。")));
                    return plan;
                }
                if (t.kind == sql::TokenKind::Word && t.upper == QLatin1String("WHERE")) {
                    whereIdx = i;
                    break;
                }
            }
        }

        if (setIdx <= 1) {
            plan.warnings.append(quesail::trText(QStringLiteral("未能定位 UPDATE 语句的 SET 子句或目标表。")));
            return plan;
        }

        const QStringList tableParts = parseTablePartsFromTokens(tokens, 1, setIdx, nullptr);
        if (tableParts.isEmpty()) {
            plan.warnings.append(quesail::trText(QStringLiteral("未能定位 UPDATE 语句的目标表名。")));
            return plan;
        }

        QStringList qualifiedParts = tableParts;
        if (qualifiedParts.size() == 1 && !schema.trimmed().isEmpty())
            qualifiedParts.prepend(schema.trimmed());
        const QString qTarget = quoteQualifiedParts(qualifiedParts, kind);
        const QString qBackup = buildBackupTableName(tableParts, schema, kind);

        const int setEnd = (whereIdx > setIdx) ? whereIdx : tokEnd;
        const QStringList assignedCols = extractSetColumns(tokens, setIdx, setEnd);

        QString whereClause;
        if (whereIdx >= 0 && whereIdx + 1 < tokEnd) {
            int whereEnd = tokEnd;
            depth = 0;
            for (int i = whereIdx + 1; i < tokEnd; ++i) {
                const auto &t = tokens.at(i);
                if (t.text == QLatin1String("(")) ++depth;
                else if (t.text == QLatin1String(")") && depth > 0) --depth;
                else if (depth == 0 && t.kind == sql::TokenKind::Word &&
                         (t.upper == QLatin1String("ORDER") || t.upper == QLatin1String("LIMIT") ||
                          t.upper == QLatin1String("RETURNING") || t.upper == QLatin1String("OUTPUT"))) {
                    whereEnd = i;
                    break;
                }
            }
            if (whereEnd > whereIdx + 1) {
                whereClause = sliceUtf8(stmtUtf8, tokens.at(whereIdx + 1).begin, tokens.at(whereEnd - 1).end);
            }
        }

        plan.supported = true;
        plan.reversible = true;
        plan.operation = QStringLiteral("UPDATE");
        plan.targetTable = qTarget;
        plan.snapshotBackupSql = buildCreateBackupSql(kind, qBackup, qTarget, whereClause);
        plan.affectedPreviewSql = whereClause.isEmpty()
            ? QStringLiteral("SELECT * FROM %1;").arg(qTarget)
            : QStringLiteral("SELECT * FROM %1 WHERE %2;").arg(qTarget, whereClause);
        plan.rollbackSql = buildUpdateRollbackSql(kind, qTarget, qBackup, assignedCols);
        plan.warnings.append(quesail::trText(QStringLiteral("请确认回滚语句中的关联主键列与目标表主键一致。")));
        if (whereClause.isEmpty()) {
            plan.warnings.append(quesail::trText(QStringLiteral("该 UPDATE 语句缺少 WHERE 条件，将更新整张表所有行，请先核对影响范围。")));
        }
        return plan;
    }

    if (op == QLatin1String("TRUNCATE")) {
        int idx = 1;
        if (idx < tokEnd && tokens.at(idx).kind == sql::TokenKind::Word &&
            tokens.at(idx).upper == QLatin1String("TABLE")) {
            ++idx;
        }
        if (idx < tokEnd && tokens.at(idx).kind == sql::TokenKind::Word &&
            tokens.at(idx).upper == QLatin1String("ONLY")) {
            ++idx;
        }
        const QStringList tableParts = parseTablePartsFromTokens(tokens, idx, tokEnd, nullptr);
        if (tableParts.isEmpty()) {
            plan.warnings.append(quesail::trText(QStringLiteral("未能定位 TRUNCATE 语句的目标表名。")));
            return plan;
        }
        QStringList qualifiedParts = tableParts;
        if (qualifiedParts.size() == 1 && !schema.trimmed().isEmpty())
            qualifiedParts.prepend(schema.trimmed());
        const QString qTarget = quoteQualifiedParts(qualifiedParts, kind);
        const QString qBackup = buildBackupTableName(tableParts, schema, kind);

        plan.supported = true;
        plan.reversible = false;
        plan.operation = QStringLiteral("TRUNCATE");
        plan.targetTable = qTarget;
        plan.snapshotBackupSql = buildCreateBackupSql(kind, qBackup, qTarget, {});
        plan.affectedPreviewSql = QStringLiteral("SELECT COUNT(*) AS total_rows FROM %1;").arg(qTarget);
        plan.rollbackSql = QStringLiteral(
                               "-- %1\n"
                               "INSERT INTO %2\n"
                               "SELECT * FROM %3;")
                               .arg(quesail::trText(QStringLiteral("TRUNCATE TABLE 不可在事务内直接回滚；如已提前执行上方快照备份，可用以下语句回填：")),
                                    qTarget, qBackup);
        plan.warnings.append(quesail::trText(QStringLiteral("TRUNCATE TABLE 属于不可逆操作，会清空全表数据并重置高水位/自增计数，必须在执行前完成快照备份。")));
        return plan;
    }

    if (op == QLatin1String("DROP") && tokEnd >= 2 &&
        tokens.at(1).kind == sql::TokenKind::Word && tokens.at(1).upper == QLatin1String("TABLE")) {
        int idx = 2;
        if (idx + 1 < tokEnd && tokens.at(idx).upper == QLatin1String("IF") &&
            tokens.at(idx + 1).upper == QLatin1String("EXISTS")) {
            idx += 2;
        }
        const QStringList tableParts = parseTablePartsFromTokens(tokens, idx, tokEnd, nullptr);
        if (tableParts.isEmpty()) {
            plan.warnings.append(quesail::trText(QStringLiteral("未能定位 DROP TABLE 语句的目标表名。")));
            return plan;
        }
        QStringList qualifiedParts = tableParts;
        if (qualifiedParts.size() == 1 && !schema.trimmed().isEmpty())
            qualifiedParts.prepend(schema.trimmed());
        const QString qTarget = quoteQualifiedParts(qualifiedParts, kind);
        const QString qBackup = buildBackupTableName(tableParts, schema, kind);

        plan.supported = true;
        plan.reversible = false;
        plan.operation = QStringLiteral("DROP TABLE");
        plan.targetTable = qTarget;
        plan.snapshotBackupSql = buildCreateBackupSql(kind, qBackup, qTarget, {});
        plan.affectedPreviewSql = QStringLiteral("SELECT COUNT(*) AS total_rows FROM %1;").arg(qTarget);
        if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
            plan.rollbackSql = QStringLiteral(
                                   "-- %1\n"
                                   "FLASHBACK TABLE %2 TO BEFORE DROP;\n"
                                   "-- %3\n"
                                   "CREATE TABLE %2 AS SELECT * FROM %4;")
                                   .arg(quesail::trText(QStringLiteral("DROP TABLE 不可直接通过标准 DML 回滚；若回收站已启用，可尝试：")),
                                        qTarget,
                                        quesail::trText(QStringLiteral("或基于快照表恢复结构与数据：")),
                                        qBackup);
        } else {
            plan.rollbackSql = QStringLiteral(
                                   "-- %1\n"
                                   "-- %2\n"
                                   "-- %3\n"
                                   "INSERT INTO %4 SELECT * FROM %5;")
                                   .arg(quesail::trText(QStringLiteral("DROP TABLE 会永久删除表结构、索引、约束及数据，不可逆；")),
                                        quesail::trText(QStringLiteral("请先导出完整建表 DDL 并执行上方快照备份表后再行操作。")),
                                        quesail::trText(QStringLiteral("备份恢复示例（需先重建原表 DDL）:")),
                                        qTarget, qBackup);
        }
        plan.warnings.append(quesail::trText(QStringLiteral("DROP TABLE 属于高危不可逆操作，会同时删除表结构与全部数据，请先导出 DDL 并完成快照备份。")));
        return plan;
    }

    plan.warnings.append(quesail::trText(QStringLiteral("当前回滚演练仅支持 DELETE、UPDATE、TRUNCATE TABLE 与 DROP TABLE 语句。")));
    return plan;
}

} // namespace quesail

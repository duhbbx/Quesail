#include "agent_sample.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_safety.hpp"
#include <QJsonArray>
#include <QScopeGuard>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {
namespace ast = sql::compiler;

struct BaseTable {
    QString schema, name;
    int begin = 0, size = 0;
};

bool permittedExpression(const ast::Compilation &program, const ast::Expr &expr) {
    using Kind = ast::ExprKind;
    switch (expr.kind) {
    case Kind::Name: case Kind::Number: case Kind::String: case Kind::Null:
    case Kind::Boolean: case Kind::Star: case Kind::Unary: case Kind::Binary:
    case Kind::Between: case Kind::In: case Kind::IsNull: case Kind::Case:
    case Kind::Window: case Kind::AggregateFilter: case Kind::Interval:
    case Kind::Extract: case Kind::TruthTest: case Kind::LikeEscape:
        return !expr.query;
    case Kind::Call: {
        const auto makeName = [&program](ast::IdentifierId id) {
            return QString::fromStdString(program.ast.identifier(id)).toLower();
        };
        const auto nodeSize = expr.name.size();
        if (nodeSize == 0 || nodeSize > 2 || (nodeSize == 2 && (program.dialect != ast::Dialect::PostgreSQL ||
              makeName(expr.name.front().identifier) != "pg_catalog")) ||
            expr.name.back().quoted)
            return false;
        static const QSet<QString> functions{
            "count", "sum", "avg", "min", "max", "date", "date_trunc", "date_part", "current_date",
            "current_timestamp", "now", "abs", "lower", "upper", "length", "char_length", "coalesce",
            "concat", "round", "nullif", "greatest", "least", "substring", "left", "right",
            "row_number", "rank", "dense_rank", "lag", "lead", "trim", "day", "month", "year",
            "date_format", "date_add", "date_sub", "datediff", "stddev", "variance"};
        return functions.contains(makeName(expr.name.back().identifier));
    }
    case Kind::Cast:
    case Kind::TypedLiteral: {
        if (!expr.castType || expr.castType->name.empty() || expr.castType->name.size() > 2 ||
            expr.castType->arrayDimensions || expr.castType->structured)
            return false;
        const auto &type = expr.castType->name;
        if (type.size() == 2 && program.ast.identifier(type.front().identifier) != "pg_catalog")
            return false;
        const auto value = QString::fromStdString(program.ast.identifier(type.back().identifier)).toLower();
        static const QSet<QString> types{"date", "timestamp", "timestamptz", "time", "numeric", "decimal",
            "int", "integer", "smallint", "bigint", "float", "real", "double precision", "text", "varchar",
            "character varying", "char", "signed", "unsigned", "boolean", "bool", "interval"};
        return !type.back().quoted && types.contains(value);
    }
    default:
        return false;
    }
}

std::optional<QVector<BaseTable>> inspectSelect(const QByteArray &bytes, const ConnectionProfile &profile,
                                                const QString &scope) {
    const auto dialect = scriptDialect(profile.driver);
    if (bytes.isEmpty() || bytes.size() > 32 * 1024 || bytes.contains('\0') || bytes.contains('\\'))
        return {};
    std::string error;
    if (!sql::isSingleStatement(bytes.toStdString(), dialect, error))
        return {};
    const auto lexed = sql::lex(bytes.toStdString(), dialect);
    if (lexed.tokens.empty() || !lexed.diagnostics.empty())
        return {};
    static const QSet<QByteArray> forbidden{"INTO", "OUTFILE", "DUMPFILE", "OPERATOR", "LOCK", "FOR",
        "UNION", "EXCEPT", "INTERSECT", "WITH", "COLLATE", "PROCEDURE", "SQL_CALC_FOUND_ROWS"};
    int selectCount = 0;
    for (const auto &token : lexed.tokens) {
        const auto word = bytes.mid(token.begin, token.end - token.begin);
        if (token.kind == sql::TokenKind::Comment ||
            (token.kind == sql::TokenKind::Word && forbidden.contains(word.toUpper())) ||
            (token.kind == sql::TokenKind::Symbol && (word.contains('@') || (word.contains(':') && word != "::"))))
            return {};
        if (token.kind == sql::TokenKind::Word && word.toUpper() == "SELECT")
            ++selectCount;
    }
    if (selectCount != 1)
        return {};

    const auto sqlDialect = compilerDialectFor(profile.driver);
    if (!sqlDialect)
        return {};
    const auto program = ast::compile(*sqlDialect, bytes.toStdString());
    if (!program->syntaxValid || program->statements.size() != 1)
        return {};
    const auto &statement = program->statements.front();
    if (statement.kind != ast::StatementKind::Select || statement.tables.size() > 8 ||
        statement.setOperation || !statement.ctes.empty() || !statement.rowLocks.empty() ||
        statement.mysqlSelectInto || statement.mysqlFileOutput || program->ast.size() > 1200)
        return {};
    for (std::size_t id = 1; id <= program->ast.size(); ++id)
        if (!permittedExpression(*program, program->ast.expression(ast::ExprId(id))))
            return {};

    const bool postgres = agentUsesPostgresSql(profile.driver);
    const auto defaultSchema = postgres ? (scope.isEmpty() ? QString("public") : scope) : profile.database;
    QVector<BaseTable> tables;
    for (const auto &source : statement.tables) {
        if (source.name.empty() || source.name.size() > 2 || source.query || source.postgresTableFunction ||
            source.inheritance != ast::TableInheritance::Default || !source.indexHints.empty() || source.sampling)
            return {};
        const auto identifier = [&program, sqlDialect](const ast::NamePart &part) {
            return QString::fromStdString(ast::canonicalIdentifier(*sqlDialect, program->ast.identifier(part.identifier),
                                                                  part.quoted));
        };
        const auto schema = source.name.size() == 2 ? identifier(source.name.front()) : defaultSchema;
        const auto table = identifier(source.name.back());
        if (schema.isEmpty() || table.isEmpty() || (postgres && (!agentPostgresUserSchema(profile.driver, schema) ||
            (!scope.isEmpty() && schema != scope))) ||
            (!postgres && schema != profile.database))
            return {};
        const auto begin = source.name.front().range.begin;
        const auto end = source.name.back().range.end;
        if (begin >= end || end > std::size_t(bytes.size()))
            return {};
        tables.append({schema, table, int(begin), int(end - begin)});
    }
    return tables;
}
}

AgentToolResult queryAgentServer(Database &db, const ConnectionProfile &profile, const QString &scope,
                                 const QString &sql, int limit, const Cancellation &cancel, bool inSession) {
    auto bytes = sql.trimmed().toUtf8();
    if (bytes.endsWith(';'))
        bytes.chop(1);
    const auto verified = inspectSelect(bytes, profile, scope);
    const bool postgres = agentUsesPostgresSql(profile.driver);
    if (!verified) {
        auto message = QStringLiteral("Use one supported SELECT over authorized base tables with built-in functions, or use quesail_select.");
        if (postgres)
            message += QStringLiteral(" Use quesail_schemas for database context and exact schema names.");
        return {{}, "UNSAFE_SELECT", message};
    }
    if (!inSession) {
        const auto begin = db.execute(postgres ? "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY" :
            "START TRANSACTION READ ONLY", {}, cancel);
        if (begin.cancelled || !begin.error.isEmpty())
            return {{}, "READ_ONLY_REQUIRED", "The server did not open a read-only transaction."};
        const auto isolation = db.execute(postgres ? "SET LOCAL search_path = pg_catalog" :
            "SET SESSION sql_mode = 'NO_BACKSLASH_ESCAPES'", {}, cancel);
        if (isolation.cancelled || !isolation.error.isEmpty())
            return {{}, "READ_ONLY_REQUIRED", "The server did not enable restricted SELECT semantics."};
    } else if (!postgres) {
        const auto mode = db.execute("SET SESSION sql_mode = 'NO_BACKSLASH_ESCAPES'", {}, cancel);
        if (mode.cancelled || !mode.error.isEmpty())
            return {{}, "READ_ONLY_REQUIRED", "The server did not enable restricted SELECT semantics."};
    }
    auto tables = *verified;
    for (const auto &source : std::as_const(tables))
        if (cancel->load() || !verifyAgentBaseTable(db, profile, source.schema, source.name, cancel))
            return {{}, "TABLE_NOT_SAMPLEABLE", "A relation is outside the safe base-table scope or has unsupported columns."};
    std::sort(tables.begin(), tables.end(), [](const auto &left, const auto &right) { return left.begin > right.begin; });
    for (const auto &source : std::as_const(tables)) {
        const auto qualified = quoteAgentCatalogIdentifier(source.schema, profile.driver) + '.' +
            quoteAgentCatalogIdentifier(source.name, profile.driver);
        bytes.replace(source.begin, source.size, (postgres ? "ONLY " + qualified : qualified).toUtf8());
    }
    const auto bounded = QStringLiteral("SELECT * FROM (%1) AS quesail_agent_result LIMIT %2")
        .arg(QString::fromUtf8(bytes), QString::number(limit + 1));
    const auto result = db.execute(bounded, {limit, 128 * 1024, 4096}, cancel);
    if (result.cancelled || cancel->load())
        return {{}, "TIMEOUT", "The read-only query timed out."};
    if (!result.error.isEmpty())
        return {{}, "QUERY_FAILED", "The restricted SELECT could not run on the database."};
    auto output = agentResultData(result);
    output.insert("sql", QString::fromUtf8(bytes));
    return {output, {}, {}};
}

namespace {
QString firstSqlKeyword(const QString &sql, sql::Dialect dialect, bool *isReadOnlyPragma = nullptr) {
    const auto bytes = sql.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), std::size_t(bytes.size())), dialect);
    QString first;
    bool hasEquals = false;
    bool hasWriteKeyword = false;
    static const QSet<QString> mutatingKeywords{
        "INSERT", "UPDATE", "DELETE", "MERGE", "UPSERT", "REPLACE", "CREATE", "ALTER", "DROP", "TRUNCATE",
        "RENAME", "GRANT", "REVOKE", "CALL", "EXEC", "EXECUTE", "COPY", "ATTACH", "DETACH", "VACUUM",
        "LOAD", "IMPORT", "RESET", "PURGE", "DISCARD"
    };
    for (const auto &token : lexed.tokens) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        const auto text = QString::fromUtf8(bytes.data() + token.begin, int(token.end - token.begin));
        if (token.kind == sql::TokenKind::Symbol && text.contains('='))
            hasEquals = true;
        if (token.kind != sql::TokenKind::Word)
            continue;
        const auto upper = text.toUpper();
        if (first.isEmpty())
            first = upper;
        else if (mutatingKeywords.contains(upper))
            hasWriteKeyword = true;
    }
    if (isReadOnlyPragma)
        *isReadOnlyPragma = (first == "PRAGMA" && !hasEquals && !hasWriteKeyword);
    if (hasWriteKeyword && (first == "SELECT" || first == "WITH" || first == "EXPLAIN" || first == "VALUES" || first == "TABLE"))
        return QStringLiteral("__MUTATING__");
    return first;
}

bool isReadOnlySqlStatement(DatabaseKind kind, const QString &sql, sql::Dialect dialect) {
    bool readOnlyPragma = false;
    const auto first = firstSqlKeyword(sql, dialect, &readOnlyPragma);
    if (first.isEmpty() || first == QStringLiteral("__MUTATING__"))
        return false;
    static const QSet<QString> readHeads{"SELECT", "WITH", "SHOW", "DESCRIBE", "DESC", "EXPLAIN", "VALUES", "TABLE"};
    if (!readHeads.contains(first) && !readOnlyPragma)
        return false;
    const auto bytes = sql.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), std::size_t(bytes.size())), dialect);
    static const QSet<QString> forbidden{"INTO", "OUTFILE", "DUMPFILE"};
    for (const auto &token : lexed.tokens) {
        if (token.kind != sql::TokenKind::Word)
            continue;
        const auto upper = QString::fromUtf8(bytes.data() + token.begin, int(token.end - token.begin)).toUpper();
        if (forbidden.contains(upper)) {
            if (upper == "OUTFILE" || upper == "DUMPFILE")
                return false;
            // Allow SELECT ... INTO? Block INTO in read-only query to avoid SELECT INTO creating tables.
            return false;
        }
    }
    const auto findings = inspectQuerySafety(kind, sql, {});
    return findings.isEmpty();
}
} // namespace

AgentToolResult queryGenericSqlServer(Database &db, const ConnectionProfile &profile, const QString &schema,
                                      const QString &sql, int limit, const Cancellation &cancel, bool inSession) {
    const auto trimmed = sql.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 32 * 1024 || trimmed.contains(QChar::Null))
        return {{}, "INVALID_ARGUMENTS", "Provide a non-empty SQL query within 32 KiB."};
    const auto dialect = connectionScriptDialect(profile);
    std::string error;
    const auto bytes = trimmed.toUtf8();
    if (!sql::isSingleStatement(std::string_view(bytes.constData(), std::size_t(bytes.size())), dialect, error))
        return {{}, "UNSAFE_SELECT", "Only a single read-only query statement is allowed per query unit."};
    if (!isReadOnlySqlStatement(profile.driver, trimmed, dialect))
        return {{}, "UNSAFE_SELECT", "Only read-only SELECT, WITH, SHOW, DESCRIBE, or EXPLAIN statements are allowed here."};
    if (!inSession && !schema.isEmpty()) {
        try {
            applyQuerySchema(db, profile, schema, cancel);
        } catch (const std::exception &) {
            // Drivers without independent session schema switching accept qualified object names.
        }
    }
    const auto result = db.execute(trimmed, {limit, 128 * 1024, 4096}, cancel);
    if (result.cancelled || cancel->load())
        return {{}, "TIMEOUT", "The read-only query timed out."};
    if (!result.error.isEmpty())
        return {{}, "QUERY_FAILED", result.error.left(600)};
    auto output = agentResultData(result);
    output.insert("sql", trimmed);
    return {output, {}, {}};
}

AgentToolResult executeAgentSql(Database &db, const ConnectionProfile &profile, const QString &schema,
                                const QString &sql, int limit, bool transactional, AgentPermission permission,
                                int statementLimit, const Cancellation &cancel) {
    if (permission < AgentPermission::DataWrite)
        return {{}, "WRITE_NOT_ALLOWED", "Executing modifying SQL requires Data Write or Full Access permission."};
    const auto trimmed = sql.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null))
        return {{}, "INVALID_ARGUMENTS", "Provide non-empty SQL statements to execute."};
    const auto dialect = connectionScriptDialect(profile);
    const auto bytes = trimmed.toUtf8();
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    std::vector<sql::StatementSpan> spans;
    try {
        spans = sql::splitStatements(source, dialect, {64 * 1024, std::size_t(std::max(1, statementLimit))});
    } catch (const std::exception &err) {
        return {{}, "INVALID_SQL", QString::fromUtf8(err.what()).left(600)};
    }
    if (spans.empty())
        return {{}, "INVALID_SQL", "No executable SQL statements found."};

    QVector<QPair<QString, bool>> statements;
    statements.reserve(int(spans.size()));
    for (const auto &span : spans) {
        const auto part = sql::statementSource(source, span, dialect);
        const auto statement = QString::fromUtf8(part.data(), int(part.size())).trimmed();
        if (statement.isEmpty())
            continue;
        if (permission == AgentPermission::DataWrite) {
            const bool readOnly = isReadOnlySqlStatement(profile.driver, statement, dialect);
            if (!readOnly) {
                const auto first = firstSqlKeyword(statement, dialect);
                if (first != "INSERT" && first != "UPDATE" && first != "DELETE")
                    return {{}, "WRITE_NOT_ALLOWED",
                            "Data Write permission only allows read queries, INSERT, or filtered UPDATE/DELETE statements. Full Access is required for DDL and unfiltered modifications."};
                if (first == "UPDATE" || first == "DELETE") {
                    const auto findings = inspectQuerySafety(profile.driver, statement, {});
                    const bool safe = !findings.isEmpty() && std::all_of(findings.cbegin(), findings.cend(), [](const auto &f) {
                        return !f.syntaxError && f.risk == QueryRisk::None;
                    });
                    if (!safe)
                        return {{}, "WRITE_NOT_ALLOWED",
                                "Data Write requires a valid WHERE filter on UPDATE/DELETE. Full Access is required for unfiltered modifications."};
                }
            }
        }
        statements.append({statement, span.compound});
    }
    if (statements.isEmpty())
        return {{}, "INVALID_SQL", "No executable SQL statements found."};

    if (!schema.isEmpty()) {
        try {
            applyQuerySchema(db, profile, schema, cancel);
        } catch (const std::exception &) {
            // Drivers without session schema switching rely on qualified names.
        }
    }

    bool began = false;
    if (transactional) {
        const auto tx = db.transaction(TransactionAction::Begin, cancel);
        if (!tx.error.isEmpty() || tx.cancelled)
            return {{}, "TRANSACTION_FAILED", tx.error.isEmpty() ? QStringLiteral("Could not begin transaction.") : tx.error.left(600)};
        began = true;
    }
    const auto rollbackOnExit = qScopeGuard([&] {
        if (began) {
            try {
                db.transaction(TransactionAction::Rollback, cancellation());
            } catch (const std::exception &) {}
        }
    });

    QJsonArray results;
    qint64 totalAffectedRows = 0;
    const QueryLimits limits{limit, 256 * 1024, 8192};
    for (int i = 0; i < statements.size(); ++i) {
        if (cancel && cancel->load())
            return {{}, "TIMEOUT", "SQL execution exceeded its time limit."};
        const auto &[statement, compound] = statements.at(i);
        const auto result = compound
            ? db.executeDefinition(statement, limits, cancel)
            : db.execute(statement, limits, cancel);
        if (result.cancelled || (cancel && cancel->load()))
            return {{}, "TIMEOUT", QStringLiteral("Statement %1 timed out.").arg(i + 1)};
        if (!result.error.isEmpty())
            return {{}, "QUERY_FAILED", QStringLiteral("Statement %1 failed: %2").arg(i + 1).arg(result.error.left(600))};
        totalAffectedRows += result.affectedRows;
        auto item = agentResultData(result);
        item.insert("affectedRows", double(result.affectedRows));
        item.insert("elapsedMs", double(result.elapsedMs));
        item.insert("sql", statement);
        results.append(item);
    }

    if (began) {
        const auto commit = db.transaction(TransactionAction::Commit, cancel);
        if (!commit.error.isEmpty() || commit.cancelled)
            return {{}, "TRANSACTION_FAILED", commit.error.isEmpty() ? QStringLiteral("Could not commit transaction.") : commit.error.left(600)};
        began = false;
    }

    QJsonObject output{
        {"results", results},
        {"executedStatements", results.size()},
        {"totalAffectedRows", double(totalAffectedRows)}
    };
    if (results.size() == 1) {
        const auto single = results.first().toObject();
        output.insert("columns", single.value("columns"));
        output.insert("rows", single.value("rows"));
        output.insert("truncated", single.value("truncated"));
        output.insert("cellTruncated", single.value("cellTruncated"));
        output.insert("affectedRows", single.value("affectedRows"));
    }
    return {output, {}, {}};
}
}

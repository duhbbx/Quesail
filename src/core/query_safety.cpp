#include "quesail/query_safety.hpp"
#include "quesail/i18n.hpp"
#include "quesail/remote_sqlite.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <iterator>
#include <stdexcept>

namespace quesail {
namespace {
namespace sc = sql::compiler;
using Clock = std::chrono::steady_clock;

QString fromSql(std::string_view text) {
    return QString::fromUtf8(text.data(), int(text.size()));
}

std::optional<long long> integer(std::string_view value) {
    long long result;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size()) return result;
    return {};
}

// Only prove tautologies over built-in literal/boolean operators. Unknown
// (including nullable expressions) is never treated as false.
std::optional<bool> constantTruth(const sc::ASTContext& ast, sc::ExprId id,
                                  DatabaseKind kind, int depth = 0) {
    if (!id || depth >= 32) return {};
    const auto& e = ast.expression(id);
    using E = sc::ExprKind;
    if (e.kind == E::Boolean && kind != DatabaseKind::SQLite) return e.value == "TRUE";
    if (e.kind == E::Number && (isMySqlFamily(kind) || kind == DatabaseKind::SQLite)) {
        if (const auto value = integer(e.value)) return *value != 0;
    }
    if (e.kind == E::Unary && e.value == "NOT" && e.operands.size() == 1) {
        auto a = constantTruth(ast, e.operands.front(), kind, depth + 1);
        if (a) return !*a;
    }
    if (e.kind != E::Binary || e.operands.size() != 2) return {};
    if (e.value == "AND" || e.value == "OR") {
        const auto a = constantTruth(ast, e.operands[0], kind, depth + 1);
        const auto b = constantTruth(ast, e.operands[1], kind, depth + 1);
        const bool absorbing = e.value == "OR";
        if (a == absorbing || b == absorbing) return absorbing;
        if (a && b) return !absorbing;
        return {};
    }
    const auto& left = ast.expression(e.operands[0]);
    const auto& right = ast.expression(e.operands[1]);
    if (left.kind != E::Number || right.kind != E::Number) return {};
    const auto a = integer(left.value), b = integer(right.value);
    if (!a || !b) return {};
    if (e.value == "=") return *a == *b;
    if (e.value == "!=" || e.value == "<>") return *a != *b;
    if (e.value == "<") return *a < *b;
    if (e.value == "<=") return *a <= *b;
    if (e.value == ">") return *a > *b;
    if (e.value == ">=") return *a >= *b;
    return {};
}

bool previewablePredicate(const sc::ASTContext& ast, sc::ExprId id, int& budget, int depth = 0) {
    if (!id || depth >= 48 || --budget < 0) return false;
    const auto& e = ast.expression(id);
    if (e.query) return false;
    using E = sc::ExprKind;
    switch (e.kind) {
    case E::Name: case E::Boolean: case E::Null: case E::Number:
    case E::String: case E::Parameter: case E::TypedLiteral:
    case E::Between: case E::In: case E::IsNull: case E::TruthTest:
    case E::Unary: case E::Binary: case E::LikeEscape:
        return std::all_of(e.operands.begin(), e.operands.end(), [&](auto child) {
            return previewablePredicate(ast, child, budget, depth + 1);
        });
    default:
        return false;
    }
}

struct Head {
    QString operation;
    std::size_t begin = 0, end = 0;
    bool opaque = false;
};

struct DdlHead {
    QString operation, target;
    std::size_t begin = 0, end = 0;
};

DdlHead ddlHead(std::string_view source, sql::Dialect dialect) {
    const auto tokens = sql::lex(source, dialect).tokens;
    auto it = tokens.begin();
    while (it != tokens.end() && it->kind == sql::TokenKind::Comment)
        ++it;
    if (it == tokens.end() || it->kind != sql::TokenKind::Word)
        return {};
    const auto verb = fromSql(source.substr(it->begin, it->end - it->begin)).toUpper();
    if (verb != QLatin1String("CREATE") && verb != QLatin1String("ALTER") &&
        verb != QLatin1String("DROP") && verb != QLatin1String("TRUNCATE") &&
        verb != QLatin1String("RENAME")) {
        return {};
    }
    DdlHead out{verb, {}, it->begin, it->end};

    static const QSet<QString> skippedWords{
        QStringLiteral("OR"), QStringLiteral("REPLACE"), QStringLiteral("TEMP"),
        QStringLiteral("TEMPORARY"), QStringLiteral("GLOBAL"), QStringLiteral("LOCAL"),
        QStringLiteral("UNLOGGED"), QStringLiteral("UNIQUE"), QStringLiteral("FULLTEXT"),
        QStringLiteral("SPATIAL"), QStringLiteral("CONCURRENTLY"), QStringLiteral("ONLINE"),
        QStringLiteral("OFFLINE"), QStringLiteral("IF"), QStringLiteral("NOT"),
        QStringLiteral("EXISTS"), QStringLiteral("PUBLIC"), QStringLiteral("PRIVATE"),
        QStringLiteral("FORCE"), QStringLiteral("EDITIONABLE"), QStringLiteral("NONEDITIONABLE"),
        QStringLiteral("TRANSIENT"), QStringLiteral("VOLATILE"), QStringLiteral("EXTERNAL"),
        QStringLiteral("INTERNAL"), QStringLiteral("CLUSTERED"), QStringLiteral("NONCLUSTERED"),
        QStringLiteral("BITMAP"), QStringLiteral("MATERIALIZED"), QStringLiteral("RECURSIVE"),
        QStringLiteral("VIRTUAL"), QStringLiteral("ALGORITHM"), QStringLiteral("DEFINER"),
        QStringLiteral("SQL"), QStringLiteral("SECURITY"),
        QStringLiteral("TABLE"), QStringLiteral("TABLES"), QStringLiteral("VIEW"),
        QStringLiteral("INDEX"), QStringLiteral("DATABASE"), QStringLiteral("SCHEMA"),
        QStringLiteral("SEQUENCE"), QStringLiteral("TRIGGER"), QStringLiteral("FUNCTION"),
        QStringLiteral("PROCEDURE"), QStringLiteral("PACKAGE"), QStringLiteral("BODY"),
        QStringLiteral("TYPE"), QStringLiteral("DOMAIN"), QStringLiteral("EXTENSION"),
        QStringLiteral("ROLE"), QStringLiteral("USER"), QStringLiteral("GROUP"),
        QStringLiteral("TABLESPACE"), QStringLiteral("SYNONYM"), QStringLiteral("EVENT"),
        QStringLiteral("SERVER"), QStringLiteral("WRAPPER"), QStringLiteral("PUBLICATION"),
        QStringLiteral("SUBSCRIPTION"), QStringLiteral("POLICY"), QStringLiteral("RULE"),
        QStringLiteral("OPERATOR"), QStringLiteral("CAST"), QStringLiteral("AGGREGATE"),
        QStringLiteral("COLLATION"), QStringLiteral("PARTITION"), QStringLiteral("COLUMN"),
        QStringLiteral("DATAFILE"), QStringLiteral("TEMPFILE"), QStringLiteral("CLUSTER"),
        QStringLiteral("KEYSPACE"), QStringLiteral("COLLECTION"), QStringLiteral("CATALOG"),
        QStringLiteral("STAGE"), QStringLiteral("WAREHOUSE"), QStringLiteral("PIPE"),
        QStringLiteral("STREAM"), QStringLiteral("TASK"), QStringLiteral("LINK")
    };

    ++it;
    while (it != tokens.end()) {
        if (it->kind == sql::TokenKind::Comment) {
            ++it;
            continue;
        }
        if (it->kind == sql::TokenKind::Word) {
            const auto w = fromSql(source.substr(it->begin, it->end - it->begin)).toUpper();
            if (skippedWords.contains(w)) {
                ++it;
                continue;
            }
            const std::size_t targetBegin = it->begin;
            std::size_t targetEnd = it->end;
            auto next = std::next(it);
            while (next != tokens.end()) {
                while (next != tokens.end() && next->kind == sql::TokenKind::Comment)
                    ++next;
                if (next == tokens.end() || next->kind != sql::TokenKind::Symbol ||
                    source.substr(next->begin, next->end - next->begin) != ".") {
                    break;
                }
                auto part = std::next(next);
                while (part != tokens.end() && part->kind == sql::TokenKind::Comment)
                    ++part;
                if (part == tokens.end() ||
                    (part->kind != sql::TokenKind::Word && part->kind != sql::TokenKind::Identifier)) {
                    break;
                }
                targetEnd = part->end;
                next = std::next(part);
            }
            out.target = fromSql(source.substr(targetBegin, targetEnd - targetBegin)).left(240);
            break;
        }
        if (it->kind == sql::TokenKind::Identifier) {
            const std::size_t targetBegin = it->begin;
            std::size_t targetEnd = it->end;
            auto next = std::next(it);
            while (next != tokens.end()) {
                while (next != tokens.end() && next->kind == sql::TokenKind::Comment)
                    ++next;
                if (next == tokens.end() || next->kind != sql::TokenKind::Symbol ||
                    source.substr(next->begin, next->end - next->begin) != ".") {
                    break;
                }
                auto part = std::next(next);
                while (part != tokens.end() && part->kind == sql::TokenKind::Comment)
                    ++part;
                if (part == tokens.end() ||
                    (part->kind != sql::TokenKind::Word && part->kind != sql::TokenKind::Identifier)) {
                    break;
                }
                targetEnd = part->end;
                next = std::next(part);
            }
            out.target = fromSql(source.substr(targetBegin, targetEnd - targetBegin)).left(240);
            break;
        }
        break;
    }
    return out;
}

Head mutationHead(std::string_view source, sql::Dialect dialect, bool* explainStart = nullptr,
                  bool explainAliases = false) {
    const auto tokens = sql::lex(source, dialect).tokens;
    int depth = 0;
    bool with = false, alter = false, first = true, explain = false, analyze = false, opening = false;
    bool procedural = false, oracleAlterTablespace = false;
    Head possible;
    for (auto current = tokens.begin(); current != tokens.end(); ++current) {
        const auto& t = *current;
        const auto spelling = source.substr(t.begin, t.end - t.begin);
        if (t.kind == sql::TokenKind::Comment) {
            const auto prefix = spelling.substr(0, 4);
            if (dialect == sql::Dialect::MySQL &&
                (prefix.substr(0, 3) == "/*!" || prefix == "/*M!")) {
                static const QRegularExpression contained(
                    R"(\b(?:UPDATE|DELETE|TRUNCATE|DROP|DISCARD|RESET\s+(?:MASTER|REPLICA|SLAVE|BINARY\s+LOGS)|PURGE\s+(?:BINARY|MASTER)\s+LOGS)\b)",
                    QRegularExpression::CaseInsensitiveOption);
                if (contained.match(fromSql(spelling)).hasMatch())
                    possible = {"可执行注释", t.begin, t.end, true};
            }
            continue;
        }
        if (t.kind == sql::TokenKind::Symbol) {
            if (spelling == "(") ++depth;
            if (spelling == ")") --depth;
            opening = spelling == "(";
            continue;
        }
        const bool firstInCte = opening && with && depth == 1;
        opening = false;
        if (t.kind != sql::TokenKind::Word || (depth != 0 && !explain && !firstInCte)) continue;
        const auto word = fromSql(spelling).toUpper();
        if (first) {
            if (dialect == sql::Dialect::Oracle && (word == "ALTER" || word == "DROP")) {
                const auto next = std::find_if(std::next(current), tokens.end(),
                    [](const auto& token) { return token.kind != sql::TokenKind::Comment; });
                if (next != tokens.end() && next->kind == sql::TokenKind::Word &&
                    fromSql(source.substr(next->begin, next->end - next->begin)).toUpper() == "TABLESPACE") {
                    if (word == "DROP") return {"DROP TABLESPACE", t.begin, next->end, false};
                    oracleAlterTablespace = true;
                }
            }
            if (dialect == sql::Dialect::MySQL && (word == "RESET" || word == "PURGE")) {
                const auto match = [&](std::initializer_list<std::string_view> suffix) -> Head {
                    auto next = std::next(current);
                    auto end = t.end;
                    auto operation = word;
                    for (auto expected : suffix) {
                        while (next != tokens.end() && next->kind == sql::TokenKind::Comment) ++next;
                        if (next == tokens.end() || next->kind != sql::TokenKind::Word ||
                            fromSql(source.substr(next->begin, next->end - next->begin)).toUpper() != fromSql(expected)) return {};
                        operation += " " + fromSql(expected);
                        end = next->end;
                        ++next;
                    }
                    return {operation, t.begin, end, false};
                };
                if (word == "RESET") {
                    for (const auto *entry : {"MASTER", "REPLICA", "SLAVE"})
                        if (auto head = match({entry}); !head.operation.isEmpty()) return head;
                    if (auto head = match({"BINARY", "LOGS", "AND", "GTIDS"}); !head.operation.isEmpty()) return head;
                } else {
                    for (const auto *entry : {"BINARY", "MASTER"})
                        if (auto head = match({entry, "LOGS"}); !head.operation.isEmpty()) return head;
                }
            }
            first = false;
            with = word == "WITH";
            alter = word == "ALTER";
            explain = word == "EXPLAIN" || (explainAliases && (word == "DESC" || word == "DESCRIBE"));
            if (explainStart) *explainStart = explain;
            procedural = word == "BEGIN" || word == "DECLARE" || word == "DO" || word == "MERGE";
        }
        if (firstInCte && (word == "DELETE" || word == "UPDATE")) {
            possible = {word, t.begin, t.end, true};
            continue;
        }
        if (explain && (word == "ANALYZE" || word == "ANALYSE")) analyze = true;
        if (explain && analyze && depth == 0 && word == "WITH") with = true;
        if (alter && depth == 0 && (dialect == sql::Dialect::MySQL || dialect == sql::Dialect::ClickHouse ||
                                   dialect == sql::Dialect::Oracle) &&
            (word == "DROP" || word == "TRUNCATE" || (word == "DISCARD" && dialect == sql::Dialect::MySQL))) {
            const auto next = std::find_if(std::next(current), tokens.end(),
                [](const auto& token) { return token.kind != sql::TokenKind::Comment; });
            if (next != tokens.end() && next->kind == sql::TokenKind::Word) {
                const auto selector = fromSql(source.substr(next->begin, next->end - next->begin)).toUpper();
                if (selector == "PARTITION" || (dialect == sql::Dialect::Oracle &&
                    (selector == "PARTITIONS" || selector == "SUBPARTITION" || selector == "SUBPARTITIONS")))
                    return {word + " " + selector, t.begin, next->end, false};
                if (oracleAlterTablespace && word == "DROP" && (selector == "DATAFILE" || selector == "TEMPFILE"))
                    return {word + " " + selector, t.begin, next->end, false};
            }
        }
        if (depth == 0 && (word == "DELETE" || word == "UPDATE" || word == "TRUNCATE") &&
            (!explain || analyze)) {
            if (with && possible.opaque) return possible;
            return {word, t.begin, t.end, alter || explain || procedural};
        }
        if (depth == 0 && word == "DROP") return {word, t.begin, t.end, alter || explain};
        if (!with && !alter && !explain && !procedural) break;
        if (!procedural && depth == 0 && (word == "SELECT" || word == "INSERT" || word == "MERGE")) break;
    }
    return possible;
}

struct DynamicSafetyFinding {
    sc::SourceRange source;
    QuerySafetyFinding finding;
};

template <class Parse>
std::optional<DynamicSafetyFinding> inspectTrinoImmediateWrite(
        const sc::Compilation& owner, const sc::Statement& outer, sql::Dialect dialect, const Parse& parse) {
    if (!outer.prepared || outer.prepared->action != sc::PreparedAction::ExecuteImmediate)
        return {};
    const auto& literal = owner.ast.expression(outer.prepared->source);
    const auto head = mutationHead(literal.value, dialect);
    if (head.operation.isEmpty()) return {};
    DynamicSafetyFinding result;
    result.source = literal.range;
    auto& finding = result.finding;
    finding.operation = head.operation;
    finding.risk = head.operation == "DROP" || head.operation == "TRUNCATE"
        ? QueryRisk::Destructive : QueryRisk::Unverified;
    finding.impact = {ImpactStatus::Unavailable, 0, -1, false,
        "EXECUTE IMMEDIATE 中的写入使用当前会话上下文，影响范围待确认"};
    const auto body = parse(literal.value);
    if (!body->syntaxValid || body->statements.size() != 1) return result;
    const auto& write = body->statements.front();
    if (write.kind == sc::StatementKind::Update || write.kind == sc::StatementKind::Delete)
        finding.risk = !write.where ? QueryRisk::NoFilter :
            constantTruth(body->ast, write.where, DatabaseKind::Trino) == true
                ? QueryRisk::AlwaysTrue : QueryRisk::None;
    const auto* names = write.target ? &write.target->name : write.ddl ? &write.ddl->name : nullptr;
    if (names && !names->empty())
        finding.target = fromSql(std::string_view(literal.value).substr(
            names->front().range.begin, names->back().range.end - names->front().range.begin)).left(240);
    return result;
}

void planRelationalProbe(QuerySafetyFinding& finding, std::string_view source,
                         const sc::Compilation& parsed, const sc::Statement& stmt) {
    if (!stmt.target || stmt.target->name.empty() || stmt.target->query ||
        !stmt.ctes.empty() || !stmt.deleteTargets.empty() || stmt.limit.offset ||
        stmt.limit.withTies || stmt.limit.rowNumberRange || stmt.outputInto || stmt.db2BusinessPortion ||
        stmt.exasolSkyline ||
        (stmt.targetInTables ? stmt.tables.size() != 1 : !stmt.tables.empty())) return;
    const auto& target = *stmt.target;
    if (target.oracleDatabaseLink) {
        finding.impact.detail = "目标通过 Oracle 数据库链接访问，无法在当前数据库预查";
        return;
    }
    if (!target.sqlServerHints.empty() || target.sampling || target.clickHouseSampling || target.jsonTable ||
        target.tiDbSnapshot || target.pivot || target.unpivot || target.rowMatch ||
        target.postgresFunction != sc::PostgresRowFunction::None) return;
    if (stmt.limit.count) {
        const auto& limit = parsed.ast.expression(stmt.limit.count);
        const auto count = limit.kind == sc::ExprKind::Number ? integer(limit.value) : std::nullopt;
        if (!count || *count < 0) return;
        finding.writeLimit = *count;
    }
    int budget = 1024;
    if (stmt.where && !previewablePredicate(parsed.ast, stmt.where, budget)) return;
    // MySQL executable comments and server hints can change a copied fragment.
    for (const auto& token : parsed.tokens)
        if (token.kind == sc::TokenKind::Comment) {
            const auto raw = source.substr(token.range.begin, token.range.end - token.range.begin);
            if (raw.substr(0, 3) == "/*!" || raw.substr(0, 4) == "/*M!") return;
        }
    const auto tableRange = target.range;
    if (tableRange.begin >= tableRange.end || tableRange.end > source.size()) return;
    QByteArray predicate;
    if (stmt.where) {
        const auto range = parsed.ast.expression(stmt.where).range;
        std::size_t start = range.begin, end = range.end;
        for (const auto& token : parsed.tokens) {
            if (token.range.begin >= range.begin) break;
            if (token.range.begin < tableRange.end) continue;
            if (token.kind == sc::TokenKind::Word && token.value == "WHERE")
                start = token.range.end;
        }
        if (start == range.begin) return;
        // The parser's expression range may omit parentheses around either
        // operand. Match the copied delimiters before issuing a probe.
        int balance = 0;
        for (const auto& token : parsed.tokens) {
            if (token.range.begin < start || token.kind == sc::TokenKind::Comment) continue;
            if (token.range.begin >= range.end) {
                if (balance == 0 || token.kind != sc::TokenKind::Symbol || token.value != ")") break;
                end = token.range.end;
            }
            if (token.kind != sc::TokenKind::Symbol) continue;
            if (token.value == "(") ++balance;
            if (token.value == ")") --balance;
        }
        if (balance || end > source.size()) return;
        predicate = QByteArray(source.data() + start, int(end - start));
        finding.predicateOffset = int(start);
    }
    finding.table = QByteArray(source.data() + tableRange.begin, int(tableRange.end - tableRange.begin));
    finding.predicate = std::move(predicate);
    finding.impact.status = ImpactStatus::Pending;
}

bool safeMongoFilter(const QJsonValue& value, int depth = 0) {
    if (depth >= 32) return false;
    if (value.isArray()) {
        for (const auto& child : value.toArray())
            if (!safeMongoFilter(child, depth + 1)) return false;
    } else if (value.isObject()) {
        static const QStringList operators{"$and", "$or", "$nor", "$not", "$eq", "$ne",
            "$gt", "$gte", "$lt", "$lte", "$in", "$nin", "$exists", "$all", "$elemMatch",
            "$size", "$type", "$regex", "$options", "$oid", "$date", "$numberLong",
            "$numberInt", "$numberDouble", "$numberDecimal"};
        const auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            if ((it.key().startsWith('$') && !operators.contains(it.key())) ||
                !safeMongoFilter(it.value(), depth + 1)) return false;
    }
    return true;
}

QVector<QuerySafetyFinding> inspectCommands(DatabaseKind kind, const QString& text,
                                            const QuerySafetyPolicy& policy) {
    QVector<QuerySafetyFinding> out;
    if (isRedisFamily(kind)) {
        int offset = 0, index = 0, lineNumber = 1;
        for (const auto& line : text.split('\n')) {
            if (index >= 256) break;
            const auto parsed = parseRedisCommand(line);
            if (!parsed.arguments.isEmpty()) {
                const auto verb = QString::fromLatin1(parsed.arguments.front()).toUpper();
                const int keys = parsed.arguments.size() - 1;
                const bool flush = verb == "FLUSHALL" || verb == "FLUSHDB";
                if (flush || ((verb == "DEL" || verb == "UNLINK") && keys >= policy.rowThreshold)) {
                    QuerySafetyFinding item;
                    item.index = index;
                    item.line = lineNumber;
                    item.begin = offset + int(line.indexOf(line.trimmed()));
                    item.end = item.begin + verb.size();
                    item.operation = verb;
                    item.risk = QueryRisk::Destructive;
                    if (flush) {
                        item.matchCommand = verb == "FLUSHDB" ? QStringLiteral("DBSIZE") : QStringLiteral("INFO keyspace");
                        item.impact.status = ImpactStatus::Pending;
                    } else item.impact.detail = quesail::trText(QString("命令最多指定了 %1 个键")).arg(keys);
                    out << std::move(item);
                }
                ++index;
            }
            offset += int(line.size()) + 1;
            ++lineNumber;
        }
        return out;
    }
    const auto parsed = parseDocumentCommand(text);
    if (!parsed.error.isEmpty() || parsed.name.isEmpty()) return out;
    const bool deleting = parsed.name == "delete";
    const bool updating = parsed.name == "update";
    const bool dropping = parsed.name == "drop" || parsed.name == "dropDatabase";
    if (!deleting && !updating && !dropping) return out;
    const auto actions = parsed.options.value(deleting ? "deletes" : "updates").toArray();
    const auto multi = [deleting](const QJsonObject& item) {
        return deleting ? item.value("limit").toInt(-1) == 0 : item.value("multi").toBool();
    };
    QuerySafetyFinding item;
    item.begin = parsed.position;
    item.end = item.begin + parsed.name.size() + 2;
    item.line = text.left(item.begin).count('\n') + 1;
    item.operation = parsed.name;
    item.target = parsed.options.value(parsed.name).toString();
    if (dropping) item.risk = QueryRisk::Destructive;
    for (const auto& action : actions) {
        const auto row = action.toObject();
        if (multi(row) && row.value("q").isObject() && row.value("q").toObject().isEmpty())
            item.risk = QueryRisk::NoFilter;
    }
    if ((actions.size() == 1 && multi(actions.first().toObject())) || parsed.name == "drop") {
        const auto row = actions.isEmpty() ? QJsonObject{} : actions.first().toObject();
        const auto query = actions.isEmpty() ? QJsonValue(QJsonObject{}) : row.value("q");
        if (query.isObject() && !row.contains("collation") && safeMongoFilter(query)) {
            const auto command = [&](const QJsonValue& filter) {
                auto body = QJsonDocument(QJsonObject{{"query", filter},
                    {"limit", policy.rowThreshold}, {"maxTimeMS", policy.timeoutMs}}).toJson(QJsonDocument::Compact);
                const auto head = QJsonDocument(QJsonArray{item.target}).toJson(QJsonDocument::Compact);
                return QString::fromUtf8("{\"count\":" + head.mid(1, head.size()-2) + "," + body.mid(1));
            };
            item.matchCommand = command(query);
            item.totalCommand = command(QJsonObject{});
            item.impact.status = ImpactStatus::Pending;
        }
    }
    if (dropping || actions.size() > 1 || std::any_of(actions.begin(), actions.end(),
            [&](const QJsonValue& action) { return multi(action.toObject()); })) {
        if (item.impact.status != ImpactStatus::Pending)
            item.impact = {ImpactStatus::Unavailable, 0, -1, false, "此命令没有可安全生成的预查"};
        out << std::move(item);
    }
    return out;
}

QString limitedSelect(DatabaseKind kind, const QByteArray& table, const QByteArray& predicate, int cap) {
    const auto from = " FROM " + QString::fromUtf8(table);
    const auto where = predicate.isEmpty() ? QString{} : " WHERE (" + QString::fromUtf8(predicate) + "\n)";
    const auto select = QStringLiteral("SELECT 1 AS quesail_row");
    QString read;
    if (kind == DatabaseKind::SQLServer)
        read = QString("SELECT TOP (%1) 1 AS quesail_row").arg(cap) + from + where;
    else if (usesOracleSql(kind) || kind == DatabaseKind::Dameng)
        read = select + from + (where.isEmpty() ? " WHERE " : where + " AND ") +
            QString("ROWNUM <= %1").arg(cap);
    else if (kind == DatabaseKind::Db2 || kind == DatabaseKind::Firebird)
        read = select + from + where + QString(" FETCH FIRST %1 ROWS ONLY").arg(cap);
    else
        read = select + from + where + QString(" LIMIT %1").arg(cap);
    return "SELECT COUNT(*) FROM (" + read + ") quesail_impact";
}

int countNative(Database& db, DatabaseKind kind, const QString& command, int cap,
                const Cancellation& stop) {
    auto result = db.execute(command, {1, 8192, 8192}, stop);
    if (result.cancelled || !result.error.isEmpty() || result.cellTruncated || result.rows.isEmpty() ||
        result.rows.front().isEmpty()) throw std::runtime_error("read-only count failed");
    // The Redis result also includes the path of the response element.
    const auto cell = result.rows.front().back();
    bool ok = false;
    qint64 count = 0;
    if (isMongoFamily(kind)) {
        const auto value = QJsonDocument::fromJson(cell.toString().toUtf8()).object().value("n");
        count = value.isDouble() ? qint64(value.toDouble()) : value.toObject().value("$numberLong").toString().toLongLong(&ok);
        ok |= value.isDouble();
    } else if (command == "DBSIZE") {
        count = cell.toLongLong(&ok);
    } else {
        static const QRegularExpression keys(R"((?:^|\n)db\d+:keys=(\d+))");
        const auto info = cell.toString();
        auto matches = keys.globalMatch(info);
        ok = info.startsWith("# Keyspace");
        while (matches.hasNext() && count < cap) {
            bool valid = false;
            const auto number = matches.next().captured(1).toLongLong(&valid);
            ok &= valid;
            if (valid) count += std::min<qint64>(number, cap);
        }
    }
    if (!ok || count < 0) throw std::runtime_error("invalid count");
    return int(std::min<qint64>(count, cap));
}
} // namespace

bool mightNeedQuerySafety(DatabaseKind kind, const QString& text) {
    if (text.isEmpty()) return false;
    if (isCommandDatabase(kind)) return true;
    static const QRegularExpression candidate(
        R"(\b(?:UPDATE|DELETE|TRUNCATE|DROP|DISCARD|RESET|PURGE|CREATE|ALTER|RENAME)\b)",
        QRegularExpression::CaseInsensitiveOption);
    return candidate.match(text).hasMatch();
}

QVector<QuerySafetyFinding> inspectQuerySafety(DatabaseKind kind, const QString& text,
        const QuerySafetyPolicy& policy, const Cancellation& stop,
        std::optional<sql::Dialect> lexicalDialect) {
    QVector<QuerySafetyFinding> out;
    if (!policy.enabled || !mightNeedQuerySafety(kind, text)) return out;
    if (usesRemoteSqliteDialect(kind) && isSqliteHttpInfoCommand(text)) return {};
    if (isCommandDatabase(kind)) return inspectCommands(kind, text, policy);
    const auto bytes = text.toUtf8();
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    const auto dialect = lexicalDialect.value_or(scriptDialect(kind));
    const auto spans = sql::splitStatements(source, dialect, {sql::ScriptLimits{}.bytes, sql::maxQueryStatements});
    const auto frontend = compilerProfileFor(kind).value_or(sc::DialectProfile{sc::Dialect::Oracle});
    const auto deadline = Clock::now() + std::chrono::milliseconds(220);
    const auto parse = [&](std::string_view sql, sql::Dialect lexing) {
        sc::LanguageOptions options;
        options.extension = lexing == sql::Dialect::H2MsSqlServer ? sc::SqlExtension::H2MsSqlServer
                                                                  : frontend.extension;
        options.limits.nodes = 12000;
        options.limits.tokens = 30000;
        options.limits.statements = 1;
        options.shouldStop = [stop, deadline] { return (stop && stop->load()) || Clock::now() >= deadline; };
        return sc::compile(frontend.dialect, std::string(sql), options);
    };
    struct InspectionUnit {
        std::size_t index, begin;
        std::string_view sql;
        bool procedural = false, uncertain = false;
    };
    std::vector<InspectionUnit> units;
    for (std::size_t i = 0; i < spans.size(); ++i) {
        const auto span = spans[i];
        const auto original = sql::statementSource(source, span, dialect);
        if (dialect != sql::Dialect::SQLServer || !span.compound || sql::isCompoundDefinition(original, dialect)) {
            units.push_back({i, span.begin, original});
            continue;
        }
        if (stop && stop->load()) break;
        sc::RoutineCompilation batch;
        if (original.size() <= 1024 * 1024 && Clock::now() < deadline) {
            sc::LanguageOptions options;
            options.limits.nodes = 12000;
            options.limits.tokens = 30000;
            options.limits.diagnostics = 1;
            options.shouldStop = [stop, deadline] { return (stop && stop->load()) || Clock::now() >= deadline; };
            batch = sc::compileSqlServerBatch(std::string(original), options);
        }
        if (batch.ok()) {
            const auto first = units.size();
            for (const auto &node : batch.ast.nodes) {
                const auto range = node.expression;
                if (node.kind != sc::ProceduralKind::Sql || range.begin >= range.end) continue;
                units.push_back({i, span.begin + range.begin, original.substr(range.begin, range.end - range.begin), true});
            }
            std::sort(units.begin() + first, units.end(),
                [](const auto &a, const auto &b) { return a.begin < b.begin; });
        } else {
            // Keep destructive operations visible even when a batch falls outside the local grammar.
            const auto first = units.size();
            for (const auto token : sql::lex(original, dialect).tokens) {
                if (token.kind != sql::TokenKind::Word) continue;
                const auto word = original.substr(token.begin, token.end - token.begin);
                const auto operation = fromSql(word).toUpper();
                const bool ddlAllowed = policy.ddlGuard != DdlGuardMode::Allow &&
                    (operation == "CREATE" || operation == "ALTER" || operation == "RENAME");
                if (operation != "UPDATE" && operation != "DELETE" && operation != "TRUNCATE" &&
                    operation != "DROP" && !ddlAllowed)
                    continue;
                units.push_back({i, span.begin + token.begin, word, true, true});
                if (units.size() - first >= 64) break;
            }
        }
    }
    std::size_t lastByte = 0;
    int position = 0, line = 1;
    const auto advance = [&](std::size_t byte) {
        auto part = fromSql(source.substr(lastByte, byte - lastByte));
        position += int(part.size());
        line += int(part.count('\n'));
        lastByte = byte;
    };
    for (const auto &unit : units) {
        if (stop && stop->load()) break;
        const auto original = unit.sql;
        const auto lexing = sql::statementLexicalDialect(dialect, spans[unit.index]);
        const auto ddl = policy.ddlGuard != DdlGuardMode::Allow ? ddlHead(original, lexing) : DdlHead{};
        if (!ddl.operation.isEmpty() && ddl.operation != "DROP" && ddl.operation != "TRUNCATE") {
            advance(unit.begin + ddl.begin);
            QuerySafetyFinding item;
            item.index = int(unit.index);
            item.line = line;
            item.begin = position;
            advance(unit.begin + ddl.end);
            item.end = position;
            item.operation = ddl.operation;
            item.target = ddl.target;
            item.risk = QueryRisk::DdlRestricted;
            item.impact = {ImpactStatus::Unavailable, 0, -1, false,
                policy.ddlGuard == DdlGuardMode::Block ? "当前策略禁止执行 DDL 语句" : "DDL 语句不执行行数预查"};
            out << std::move(item);
            continue;
        }
        bool explainStart = false;
        auto head = mutationHead(original, lexing, &explainStart,
                                 kind == DatabaseKind::MySQL || kind == DatabaseKind::TiDB);
        std::unique_ptr<sc::Compilation> parsedExplain;
        const sc::Statement* explainedWrite = nullptr;
        if (explainStart && (kind == DatabaseKind::MySQL || kind == DatabaseKind::PostgreSQL ||
                             kind == DatabaseKind::H2 || kind == DatabaseKind::H2Legacy || kind == DatabaseKind::TiDB || kind == DatabaseKind::CockroachDb ||
                             kind == DatabaseKind::YugabyteDb || kind == DatabaseKind::Trino) &&
            original.size() <= 1024 * 1024 && Clock::now() < deadline) {
            try {
                parsedExplain = parse(original, lexing);
                if (parsedExplain->syntaxValid && parsedExplain->statements.size() == 1) {
                    const auto& explain = parsedExplain->statements.front();
                    if ((explain.postgresExplain || explain.h2Explain || explain.mysqlExplain ||
                         explain.tiDbExplain || explain.cockroachExplain || explain.trinoExplain) &&
                        explain.source) {
                        const bool analyze = (explain.postgresExplain && explain.postgresExplain->analyze()) ||
                            explain.h2Explain == sc::H2ExplainMode::Analyze ||
                            (explain.mysqlExplain && explain.mysqlExplain->analyze) ||
                            (explain.tiDbExplain && explain.tiDbExplain->analyze) ||
                            (explain.cockroachExplain && explain.cockroachExplain->analyze) ||
                            (explain.trinoExplain && explain.trinoExplain->analyze);
                        if (!analyze) continue;
                        explainedWrite = &parsedExplain->ast.query(explain.source);
                        const auto start = explainedWrite->range.begin;
                        head = mutationHead(original.substr(start), lexing);
                        head.begin += start;
                        head.end += start;
                    }
                }
            } catch (const std::exception&) {
                // Retain the lexical finding if the wrapper could not be compiled.
            }
        }
        if (head.operation.isEmpty() && kind == DatabaseKind::Trino &&
            original.size() <= 1024 * 1024 && Clock::now() < deadline) {
            static const QRegularExpression dynamicCommand(R"(\bEXECUTE\b)",
                QRegularExpression::CaseInsensitiveOption);
            if (dynamicCommand.match(fromSql(original)).hasMatch()) {
                try {
                    const auto syntax = parsedExplain ? nullptr : parse(original, lexing);
                    const auto* owner = parsedExplain ? parsedExplain.get() : syntax.get();
                    if (owner->syntaxValid && owner->statements.size() == 1) {
                        const auto& outer = explainedWrite ? *explainedWrite : owner->statements.front();
                        if (auto dynamic = inspectTrinoImmediateWrite(*owner, outer, dialect,
                                [&](std::string_view inner) { return parse(inner, lexing); })) {
                            if (policy.ddlGuard != DdlGuardMode::Allow &&
                                dynamic->finding.risk == QueryRisk::Destructive) {
                                dynamic->finding.risk = QueryRisk::DdlRestricted;
                            }
                            advance(unit.begin + dynamic->source.begin);
                            dynamic->finding.index = int(unit.index);
                            dynamic->finding.line = line;
                            dynamic->finding.begin = position;
                            advance(unit.begin + dynamic->source.end);
                            dynamic->finding.end = position;
                            out << std::move(dynamic->finding);
                        }
                    }
                } catch (const std::exception&) {
                    // The compiler diagnostics still cover malformed literal SQL.
                }
            }
        }
        if (head.operation.isEmpty()) continue;
        advance(unit.begin + head.begin);
        QuerySafetyFinding item;
        item.index = int(unit.index);
        item.line = line;
        item.begin = position;
        advance(unit.begin + head.end);
        item.end = position;
        item.operation = head.operation;
        const bool partitionOperation = head.operation.endsWith("PARTITION") || head.operation.endsWith("PARTITIONS");
        const bool replicationOperation = head.operation.startsWith("RESET ") || head.operation.startsWith("PURGE ");
        const bool oracleStorageOperation = head.operation == "DROP TABLESPACE" ||
            head.operation == "DROP DATAFILE" || head.operation == "DROP TEMPFILE";
        item.risk = (head.operation == "TRUNCATE" || head.operation == "DROP" || partitionOperation ||
                     replicationOperation || oracleStorageOperation) ?
            QueryRisk::Destructive : QueryRisk::Unverified;
        item.impact = {ImpactStatus::Unavailable, 0, -1, false, "此写入形式没有可安全生成的预查"};
        if (replicationOperation) item.impact.detail = "此操作影响日志或复制状态，无法按行数预查";
        if (oracleStorageOperation) item.impact.detail = "此操作删除表空间或数据库文件，无法按行数预查";
        if (!unit.uncertain && !head.opaque && original.size() <= 1024 * 1024 && Clock::now() < deadline) {
            try {
                auto parsed = parsedExplain ? std::move(parsedExplain) : parse(original, lexing);
                item.syntaxError = !parsed->syntaxValid && std::any_of(
                    parsed->diagnostics.begin(), parsed->diagnostics.end(), [](const auto& diagnostic) {
                        using Code = sc::DiagnosticCode;
                        return diagnostic.code == Code::ExpectedToken ||
                            diagnostic.code == Code::LexicalError || diagnostic.code == Code::InvalidEncoding;
                    });
                if (parsed->syntaxValid && parsed->statements.size() == 1) {
                    const auto& stmt = explainedWrite ? *explainedWrite : parsed->statements.front();
                    if (stmt.kind == sc::StatementKind::Update || stmt.kind == sc::StatementKind::Delete) {
                        if (stmt.target && !stmt.target->name.empty()) {
                            const auto& name = stmt.target->name;
                            const auto end = stmt.target->oracleDatabaseLink
                                ? stmt.target->oracleDatabaseLink->origin.end
                                : stmt.target->partitionSelection.empty() ? name.back().range.end
                                    : stmt.target->partitionSelectionRange.end;
                            item.target = fromSql(original.substr(name.front().range.begin,
                                end - name.front().range.begin)).left(240);
                            if (const auto& explain = parsed->statements.front().mysqlExplain;
                                explain && explain->schema && name.size() == 1)
                                item.target = QString::fromStdString(*explain->schema) + "." + item.target;
                        }
                        if (stmt.currentOf) {
                            item.risk = QueryRisk::None;
                            item.writeLimit = 1;
                            item.impact.detail = "游标定位单行，影响范围由当前会话中的游标决定";
                        } else {
                            item.risk = !stmt.where ? QueryRisk::NoFilter :
                                constantTruth(parsed->ast, stmt.where, kind) == true ? QueryRisk::AlwaysTrue : QueryRisk::None;
                            const auto& explain = parsed->statements.front().mysqlExplain;
                            if (explain && explain->schema)
                                item.impact.detail = "FOR SCHEMA 指定了其他库，本次不在当前库预查";
                            else
                                planRelationalProbe(item, original, *parsed, stmt);
                        }
                    } else if (replicationOperation && stmt.mySqlReplication) {
                        const auto &operation = *stmt.mySqlReplication;
                        if (operation.action == sc::MySqlReplicationAction::Reset) {
                            QStringList targets;
                            for (const auto &reset : operation.resets) {
                                if (reset.binaryLogs) targets << "二进制日志和 GTID 历史";
                                else if (reset.channel) targets << quesail::trText(QStringLiteral("复制通道 %1")).arg(QString::fromStdString(*reset.channel));
                                else targets << (reset.all ? "所有复制通道" : "复制通道");
                            }
                            item.target = targets.join("、").left(240);
                        } else if (operation.logFile) item.target = QString::fromStdString(*operation.logFile).left(240);
                    } else if (oracleStorageOperation && stmt.oracleStorage) {
                        const auto& operation = *stmt.oracleStorage;
                        if (operation.name) {
                            const auto range = operation.name->range;
                            item.target = fromSql(original.substr(range.begin, range.end - range.begin)).left(240);
                        }
                        if (operation.reference) {
                            const auto file = std::get_if<std::string>(&*operation.reference);
                            const auto description = file ? QString::fromStdString(*file) :
                                QString::number(qulonglong(std::get<std::uint64_t>(*operation.reference)));
                            item.target = (item.target + " · " + description).left(240);
                        }
                    } else if (stmt.oracleDatabaseLink && stmt.oracleDatabaseLink->action == sc::OracleDatabaseLinkAction::Drop) {
                        item.target = QString::fromStdString(stmt.oracleDatabaseLink->name);
                        item.impact.detail = "此操作删除 Oracle 数据库链接，无法按行数预查";
                    } else if (stmt.ddl && (stmt.kind == sc::StatementKind::Truncate ||
                               stmt.kind == sc::StatementKind::Drop ||
                               (partitionOperation && (stmt.ddl->partitionOperation || stmt.ddl->oraclePartitionOperation)))) {
                        const auto& ddl = *stmt.ddl;
                        if (!ddl.name.empty()) {
                            const auto range = sc::SourceRange{ddl.name.front().range.begin, ddl.name.back().range.end};
                            const auto table = original.substr(range.begin, range.end - range.begin);
                            item.target = fromSql(table).left(240);
                            if (const auto& operation = ddl.partitionOperation) {
                                QByteArray partitionList;
                                if (operation->all) {
                                    item.target += " (ALL)";
                                } else if (!operation->targets.empty()) {
                                    const auto start = operation->targets.front().range.begin;
                                    const auto end = operation->targets.back().range.end;
                                    const auto names = original.substr(start, end - start);
                                    item.target += " (" + fromSql(names).left(240) + ")";
                                    partitionList = QByteArray(names.data(), int(names.size()));
                                }
                                if (operation->kind == sc::PartitionOperationKind::Truncate &&
                                    (operation->all || !partitionList.isEmpty())) {
                                    item.table = QByteArray(table.data(), int(table.size()));
                                    if (!partitionList.isEmpty()) item.table += " PARTITION (" + partitionList + ")";
                                    item.impact.status = ImpactStatus::Pending;
                                }
                            }
                            if (const auto& operation = ddl.oraclePartitionOperation;
                                operation && !operation->targets.empty()) {
                                const auto start = operation->targets.front().origin.begin;
                                const auto end = operation->targets.back().origin.end;
                                item.target += " (" + fromSql(original.substr(start, end - start)).left(240) + ")";
                            }
                            if (stmt.kind == sc::StatementKind::Truncate && ddl.truncateTargets.size() == 1 &&
                                ddl.dropBehavior != sc::DropBehavior::Cascade) {
                                item.table = QByteArray(table.data(), int(table.size()));
                                if (ddl.truncateOnly) item.table.prepend("ONLY ");
                                item.impact.status = ImpactStatus::Pending;
                            }
                        }
                    }
                }
            } catch (const std::exception&) {
                // Keep the conservative lexical finding for unsupported SQL.
            }
        }
        if (unit.procedural) {
            item.impact = {ImpactStatus::Unavailable, 0, -1, false, "控制流批次的执行路径和局部变量由服务器确定，无法单独预查"};
            item.table.clear();
            item.predicate.clear();
        }
        if (policy.ddlGuard != DdlGuardMode::Allow &&
            (!ddl.operation.isEmpty() || head.operation == "DROP" || head.operation == "TRUNCATE" ||
             partitionOperation || oracleStorageOperation)) {
            item.risk = QueryRisk::DdlRestricted;
            if (!ddl.operation.isEmpty())
                item.operation = ddl.operation;
            if (item.target.isEmpty() && !ddl.target.isEmpty())
                item.target = ddl.target;
            if (policy.ddlGuard == DdlGuardMode::Block) {
                item.table.clear();
                item.predicate.clear();
                item.impact = {ImpactStatus::Unavailable, 0, -1, false, "当前策略禁止执行 DDL 语句"};
            }
        }
        out << std::move(item);
    }
    return out;
}

void measureQueryImpact(const ConnectionProfile& original, const QString& schema,
        const QuerySafetyPolicy& policy, const QVector<BoundQueryStatement>& bindings,
        QVector<QuerySafetyFinding>& findings, const Cancellation& stop, const ImpactQueryTrace& trace) {
    auto profile = original;
    const bool reproducible = profile.advanced.initialSql.trimmed().isEmpty();
    profile.advanced.initialSql.clear(); // Never replay user startup SQL.
    const int timeout = (policy.timeoutMs + 999) / 1000;
    const auto bounded = [timeout](int current) { return current > 0 ? std::min(current, timeout) : timeout; };
    profile.advanced.connectTimeout = bounded(profile.advanced.connectTimeout);
    profile.advanced.readTimeout = bounded(profile.advanced.readTimeout);
    profile.advanced.writeTimeout = bounded(profile.advanced.writeTimeout);
    if (isMySqlFamily(profile.driver) || usesNativePostgres(profile.driver) ||
        profile.driver == DatabaseKind::SQLite || profile.driver == DatabaseKind::DuckDb)
        profile.readOnly = true;
    const int cap = policy.rowThreshold;
    std::unique_ptr<Database> db;
    for (auto& item : findings) {
        if (item.impact.status != ImpactStatus::Pending) continue;
        item.impact = {ImpactStatus::Unavailable, 0, -1, false, "未取得影响范围"};
        const auto bound = std::find_if(bindings.begin(), bindings.end(),
            [&](const auto& statement) { return statement.index == item.index; });
        QVector<QVariant> values;
        auto predicate = item.predicate;
        if (!predicate.isEmpty() && !rewriteQueryPredicate(profile.driver, predicate,
                item.predicateOffset, bound == bindings.end() ? nullptr : &*bound, values)) {
            item.impact.detail = "需要已绑定且可映射的条件参数";
            continue;
        }
        if (!reproducible || item.index > 0 || stop->load()) {
            item.impact.detail = item.index > 0 ? "批次前序语句可能改变数据或会话，单独运行此句可预查" :
                "当前会话环境无法复现或预查已超时";
            continue;
        }
        try {
            if (!db) {
                db = connectDatabase(profile);
                if (!schema.isEmpty()) applyQuerySchema(*db, profile, schema, stop);
                if (profile.driver == DatabaseKind::Oracle) {
                    const auto readOnly = db->execute("SET TRANSACTION READ ONLY", {}, stop);
                    if (!readOnly.error.isEmpty() || readOnly.cancelled) throw std::runtime_error("read-only transaction unavailable");
                }
            }
            const auto count = [&](bool filtered, int limit) {
                if (stop->load()) throw std::runtime_error("impact preview stopped");
                if (limit == 0) return 0;
                const bool native = !item.matchCommand.isEmpty();
                const auto sql = native ? (filtered ? item.matchCommand : item.totalCommand) :
                    limitedSelect(profile.driver, item.table, filtered ? predicate : QByteArray{}, limit);
                if (trace) trace(item.index, filtered ? ImpactQueryKind::MatchingRows : ImpactQueryKind::TotalRows,
                                 queryTraceText(sql));
                if (native) return countNative(*db, profile.driver, sql, cap, stop);
                const QueryLimits limits{1, 4096, 64};
                const auto result = filtered && !values.isEmpty() ? db->executeBound(sql, values, limits, stop) :
                    db->execute(sql, limits, stop);
                if (!result.error.isEmpty() || result.cancelled || stop->load() ||
                    result.rows.size() != 1 || result.rows.front().size() != 1)
                    throw std::runtime_error("impact read failed");
                bool converted = false;
                const auto rows = result.rows.front().front().toLongLong(&converted);
                if (!converted || rows < 0 || rows > limit) throw std::runtime_error("invalid impact count");
                return int(rows);
            };
            const auto matchCap = int(std::min<qint64>(cap, item.writeLimit.value_or(cap)));
            const auto matched = count(true, matchCap);
            item.impact = {ImpactStatus::Measured, matched, -1,
                matched >= cap && item.writeLimit.value_or(qint64(cap) + 1) > cap, {}};
            if (matched > 0 && matched < cap &&
                (!item.totalCommand.isEmpty() || !item.table.isEmpty())) {
                const int totalLimit = item.totalCommand.isEmpty()
                    ? std::max(cap, matched * 100 / policy.percentThreshold + 1) : cap;
                const bool sameQuery = (predicate.isEmpty() && !item.table.isEmpty() && !item.writeLimit) ||
                    (!item.totalCommand.isEmpty() && item.totalCommand == item.matchCommand);
                const auto total = sameQuery ? matched : count(false, totalLimit);
                if (total >= matched && total < totalLimit) item.impact.total = total;
            }
        } catch (const std::exception&) {
            item.impact.detail = item.impact.status == ImpactStatus::Measured
                ? "未取得目标总量" : "预查失败、超时或没有读取权限";
            db.reset();
        }
    }
}

QString queryRiskMessage(QueryRisk risk) {
    switch (risk) {
    case QueryRisk::NoFilter: return "缺少筛选条件，当前操作范围内的全部数据都可能受影响。";
    case QueryRisk::AlwaysTrue: return "筛选条件恒为真，当前操作范围内的全部数据都可能受影响。";
    case QueryRisk::Destructive: return "此语句可能清除数据或删除对象。";
    case QueryRisk::Unverified: return "检测到写入语句，本地无法确认其限制条件。";
    case QueryRisk::DdlRestricted: return "包含变更或删除数据库结构的 DDL 语句。";
    default: return {};
    }
}

QString queryImpactMessage(const QueryImpact& impact) {
    if (impact.status != ImpactStatus::Measured)
        return impact.detail.isEmpty() ? QStringLiteral("未取得影响范围") : impact.detail;
    auto message = impact.atLeast ? quesail::trText(QString("预查至少匹配 %1 条")).arg(impact.matched) :
        quesail::trText(QString("预查匹配 %1 条")).arg(impact.matched);
    if (impact.total > 0)
        message += quesail::trText(QString(" / 共 %1 条（%2%）")).arg(impact.total)
            .arg(qint64(impact.matched) * 100 / impact.total);
    if (!impact.detail.isEmpty()) message += " · " + impact.detail;
    return message;
}

bool largeQueryImpact(const QueryImpact& impact, const QuerySafetyPolicy& policy) {
    return impact.status == ImpactStatus::Measured &&
        (impact.matched >= policy.rowThreshold ||
        (impact.total > 0 && qint64(impact.matched) * 100 >= qint64(impact.total) * policy.percentThreshold));
}

bool requiresQueryConfirmation(const QuerySafetyFinding& finding, const QuerySafetyPolicy& policy) {
    if (!policy.enabled)
        return false;
    if (finding.risk == QueryRisk::DdlRestricted && policy.ddlGuard != DdlGuardMode::Allow)
        return true;
    return policy.confirm && (finding.risk != QueryRisk::None ||
        largeQueryImpact(finding.impact, policy) ||
        (policy.previewBeforeRun && policy.confirmUnmeasured &&
         finding.impact.status != ImpactStatus::Measured));
}

DmlDryRunPreview buildDmlDryRunSelectSql(DatabaseKind kind, const QString& dmlSql, int previewLimit) {
    DmlDryRunPreview out;
    const QByteArray bytes = dmlSql.toUtf8();
    if (bytes.trimmed().isEmpty()) {
        out.reason = QStringLiteral("Empty SQL statement.");
        return out;
    }

    const auto lexed = sql::lex(bytes.toStdString(), scriptDialect(kind));
    if (!lexed.diagnostics.empty()) {
        out.reason = QStringLiteral("SQL contains lexical errors; cannot rewrite safely.");
        return out;
    }

    QVector<sql::Token> ts;
    ts.reserve(static_cast<int>(lexed.tokens.size()));
    for (const auto& t : lexed.tokens) {
        if (t.kind != sql::TokenKind::Comment)
            ts.push_back(t);
    }
    while (!ts.isEmpty() && ts.last().kind == sql::TokenKind::Symbol &&
           bytes.mid(ts.last().begin, ts.last().end - ts.last().begin) == ";") {
        ts.pop_back();
    }
    if (ts.isEmpty()) {
        out.reason = QStringLiteral("Empty SQL statement.");
        return out;
    }

    auto wordAt = [&](int idx) {
        return QString::fromUtf8(bytes.mid(ts[idx].begin, ts[idx].end - ts[idx].begin));
    };
    auto isWord = [&](int idx, const QLatin1String kw) {
        return ts[idx].kind == sql::TokenKind::Word && wordAt(idx).compare(kw, Qt::CaseInsensitive) == 0;
    };

    int depth = 0;
    for (int i = 0; i < ts.size(); ++i) {
        const QString w = wordAt(i);
        if (w == QLatin1String("("))
            ++depth;
        else if (w == QLatin1String(")") && depth > 0)
            --depth;
        else if (depth == 0 && w == QLatin1String(";")) {
            out.reason = QStringLiteral("Only single DML statements can be dry-run previewed.");
            return out;
        }
    }

    if (isWord(0, QLatin1String("WITH"))) {
        out.reason = QStringLiteral("CTE DML statements are not supported for automatic dry-run preview.");
        return out;
    }

    int targetStart = -1;
    int targetEnd = ts.size();
    int whereKw = -1;
    bool isDelete = false;
    bool isUpdate = false;
    if (isWord(0, QLatin1String("DELETE"))) {
        isDelete = true;
        out.operation = QStringLiteral("DELETE");
        targetStart = (ts.size() > 1 && isWord(1, QLatin1String("FROM"))) ? 2 : 1;
    } else if (isWord(0, QLatin1String("UPDATE"))) {
        isUpdate = true;
        out.operation = QStringLiteral("UPDATE");
        targetStart = 1;
    } else {
        out.reason = QStringLiteral("Dry-run SELECT preview supports UPDATE and DELETE statements only.");
        return out;
    }

    if (targetStart >= ts.size()) {
        out.reason = QStringLiteral("Missing target table in DML statement.");
        return out;
    }

    // The Oracle write's second destination and tag are not part of
    // either the DELETE row source or the filter copied into SELECT.
    const auto errorLoggingAt = [&](int i) {
        return kind == DatabaseKind::Oracle && i > targetStart && i + 1 < ts.size() &&
               isWord(i, QLatin1String("LOG")) && isWord(i + 1, QLatin1String("ERRORS"));
    };

    depth = 0;
    for (int i = targetStart; i < ts.size(); ++i) {
        const QString w = wordAt(i);
        if (w == QLatin1String("(")) {
            ++depth;
            continue;
        }
        if (w == QLatin1String(")") && depth > 0) {
            --depth;
            continue;
        }
        if (depth != 0)
            continue;
        if (isUpdate && (isWord(i, QLatin1String("JOIN")) || isWord(i, QLatin1String("FROM")) || w == QLatin1String(","))) {
            out.reason = QStringLiteral("Multi-table UPDATE cannot be safely rewritten to single-table dry-run SELECT.");
            return out;
        }
        if (isUpdate && isWord(i, QLatin1String("SET"))) {
            targetEnd = i;
            break;
        }
        if (isDelete && isWord(i, QLatin1String("WHERE"))) {
            targetEnd = i;
            whereKw = i;
            break;
        }
        if (isDelete && (isWord(i, QLatin1String("USING")) || isWord(i, QLatin1String("JOIN")) || w == QLatin1String(","))) {
            out.reason = QStringLiteral("Multi-table DELETE cannot be safely rewritten to single-table dry-run SELECT.");
            return out;
        }
        if (isWord(i, QLatin1String("RETURNING")) || isWord(i, QLatin1String("OUTPUT")) ||
            isWord(i, QLatin1String("ORDER")) || isWord(i, QLatin1String("LIMIT")) || errorLoggingAt(i)) {
            targetEnd = i;
            break;
        }
    }

    if (targetEnd <= targetStart) {
        out.reason = QStringLiteral("Could not locate target table clause.");
        return out;
    }

    if (isUpdate) {
        depth = 0;
        for (int i = targetEnd + 1; i < ts.size(); ++i) {
            const QString w = wordAt(i);
            if (w == QLatin1String("(")) ++depth;
            else if (w == QLatin1String(")") && depth > 0) --depth;
            else if (depth == 0 && (isWord(i, QLatin1String("FROM")) || isWord(i, QLatin1String("JOIN")))) {
                out.reason = QStringLiteral("Multi-table UPDATE cannot be safely rewritten to single-table dry-run SELECT.");
                return out;
            }
            else if (depth == 0 && isWord(i, QLatin1String("WHERE"))) {
                whereKw = i;
                break;
            }
        }
    }

    const QString targetClause = QString::fromUtf8(
        bytes.mid(ts[targetStart].begin, ts[targetEnd - 1].end - ts[targetStart].begin)).trimmed();
    QString whereClause;
    if (whereKw >= 0 && whereKw + 1 < ts.size()) {
        int whereEnd = ts.size();
        depth = 0;
        for (int i = whereKw + 1; i < ts.size(); ++i) {
            const QString w = wordAt(i);
            if (w == QLatin1String("(")) ++depth;
            else if (w == QLatin1String(")") && depth > 0) --depth;
            else if (depth == 0 && (isWord(i, QLatin1String("RETURNING")) || isWord(i, QLatin1String("OUTPUT")) ||
                                    isWord(i, QLatin1String("ORDER")) || isWord(i, QLatin1String("LIMIT")) ||
                                    errorLoggingAt(i))) {
                whereEnd = i;
                break;
            }
        }
        if (whereEnd > whereKw + 1) {
            whereClause = QString::fromUtf8(
                bytes.mid(ts[whereKw + 1].begin, ts[whereEnd - 1].end - ts[whereKw + 1].begin)).trimmed();
        }
    }

    const QString fromAndWhere = whereClause.isEmpty()
        ? QStringLiteral("FROM %1").arg(targetClause)
        : QStringLiteral("FROM %1 WHERE %2").arg(targetClause, whereClause);

    const int capped = qBound(1, previewLimit, 5000);
    out.supported = true;
    out.countSql = QStringLiteral("SELECT COUNT(*) AS affected_rows %1").arg(fromAndWhere);
    if (kind == DatabaseKind::SQLServer)
        out.sampleRowsSql = QStringLiteral("SELECT TOP %1 * %2").arg(capped).arg(fromAndWhere);
    else if (usesOracleSql(kind))
        out.sampleRowsSql = QStringLiteral("SELECT * %1 FETCH FIRST %2 ROWS ONLY").arg(fromAndWhere).arg(capped);
    else
        out.sampleRowsSql = QStringLiteral("SELECT * %1 LIMIT %2").arg(fromAndWhere).arg(capped);
    return out;
}

TransactionAbortAnalysis analyzeTransactionAbortError(DatabaseKind kind,
                                                      const QString& sqlState,
                                                      const QString& errorMessage) {
    TransactionAbortAnalysis out;
    const QString state = sqlState.trimmed().toUpper();
    const QString lowerMsg = errorMessage.toLower();

    // Deadlock / serialization failure already rolled back by the database server:
    // never silently re-send the failing single statement without replaying the whole transaction.
    if (state == QLatin1String("40P01") || state == QLatin1String("40001") ||
        state == QLatin1String("1213") ||
        lowerMsg.contains(QLatin1String("deadlock detected")) ||
        lowerMsg.contains(QLatin1String("deadlock found when trying to get lock")) ||
        lowerMsg.contains(QLatin1String("could not serialize access"))) {
        out.transactionAborted = true;
        out.shouldRetryStatement = false;
        out.requiresRollback = false;
        out.sqlState = state.isEmpty() ? QStringLiteral("40P01") : state;
        out.userGuidance = QStringLiteral("事务因死锁或并发冲突已被服务端回滚，请勿单独重发该语句，需从事务起点重新执行。");
        return out;
    }

    const bool pgFamily = usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL ||
                          kind == DatabaseKind::Unknown || state == QLatin1String("25P02");
    if (pgFamily && (state == QLatin1String("25P02") ||
                     lowerMsg.contains(QLatin1String("current transaction is aborted")) ||
                     lowerMsg.contains(QLatin1String("commands ignored until end of transaction block")))) {
        out.transactionAborted = true;
        out.shouldRetryStatement = false;
        out.requiresRollback = true;
        out.sqlState = QStringLiteral("25P02");
        out.recoverySql = QStringLiteral("ROLLBACK;");
        out.userGuidance = QStringLiteral("当前 PostgreSQL 事务已处于中止状态（25P02），禁止重复下发原语句；请先执行 ROLLBACK; 或回滚至 SAVEPOINT 后重试。");
        return out;
    }

    if ((kind == DatabaseKind::SQLServer || state == QLatin1String("3930")) &&
        (state == QLatin1String("3930") ||
         lowerMsg.contains(QLatin1String("current transaction cannot be committed")) ||
         lowerMsg.contains(QLatin1String("uncommittable")))) {
        out.transactionAborted = true;
        out.shouldRetryStatement = false;
        out.requiresRollback = true;
        out.sqlState = QStringLiteral("3930");
        out.recoverySql = QStringLiteral("ROLLBACK TRANSACTION;");
        out.userGuidance = QStringLiteral("当前 SQL Server 事务已进入不可提交状态（3930），禁止重发语句；请执行 ROLLBACK TRANSACTION;。");
        return out;
    }

    if (usesOracleSql(kind) || lowerMsg.contains(QLatin1String("ora-02091"))) {
        if (state == QLatin1String("ORA-02091") || lowerMsg.contains(QLatin1String("ora-02091"))) {
            out.transactionAborted = true;
            out.shouldRetryStatement = false;
            out.requiresRollback = true;
            out.sqlState = QStringLiteral("ORA-02091");
            out.recoverySql = QStringLiteral("ROLLBACK;");
            out.userGuidance = QStringLiteral("Oracle 事务已回滚或中止（ORA-02091），禁止单独重试该语句，请执行 ROLLBACK;。");
            return out;
        }
    }

    out.sqlState = state;
    return out;
}

DynamicSqlExecutionPlan buildDynamicSqlExecutionPlan(DatabaseKind kind,
                                                     const QVector<QStringList>& resultRows,
                                                     int sqlColumnIndex,
                                                     int maxStatements,
                                                     int maxTotalBytes) {
    DynamicSqlExecutionPlan plan;
    if (sqlColumnIndex < 0) {
        plan.warning = QStringLiteral("动态 SQL 列索引无效。");
        return plan;
    }

    const int cappedStatements = qBound(1, maxStatements, 10000);
    const int cappedBytes = qBound(1024, maxTotalBytes, 64 * 1024 * 1024);
    const bool allowHashComment = isMySqlFamily(kind);

    auto stripLeadingSqlComments = [allowHashComment](const QString& text) -> QString {
        int i = 0;
        const int n = text.size();
        while (i < n) {
            while (i < n && text.at(i).isSpace())
                ++i;
            if (i + 1 < n && text.at(i) == QLatin1Char('-') && text.at(i + 1) == QLatin1Char('-')) {
                i += 2;
                while (i < n && text.at(i) != QLatin1Char('\n'))
                    ++i;
                continue;
            }
            if (allowHashComment && i < n && text.at(i) == QLatin1Char('#')) {
                ++i;
                while (i < n && text.at(i) != QLatin1Char('\n'))
                    ++i;
                continue;
            }
            if (i + 1 < n && text.at(i) == QLatin1Char('/') && text.at(i + 1) == QLatin1Char('*')) {
                i += 2;
                while (i + 1 < n && !(text.at(i) == QLatin1Char('*') && text.at(i + 1) == QLatin1Char('/')))
                    ++i;
                i = (i + 1 < n) ? (i + 2) : n;
                continue;
            }
            break;
        }
        return text.mid(i);
    };

    static const QRegularExpression destructiveVerbRe(
        QStringLiteral("^\\s*(?:DROP|TRUNCATE|DELETE|ALTER|UPDATE|GRANT|REVOKE|CREATE|REPLACE)\\b"),
        QRegularExpression::CaseInsensitiveOption);

    qint64 totalBytes = 0;
    for (const QStringList& row : resultRows) {
        if (sqlColumnIndex >= row.size()) {
            ++plan.skippedEmptyCells;
            continue;
        }
        const QString stmt = row.at(sqlColumnIndex).trimmed();
        if (stmt.isEmpty()) {
            ++plan.skippedEmptyCells;
            continue;
        }
        const qint64 stmtBytes = stmt.toUtf8().size();
        if (plan.statements.size() >= cappedStatements || totalBytes + stmtBytes > cappedBytes) {
            plan.truncated = true;
            break;
        }
        totalBytes += stmtBytes;
        const QString head = stripLeadingSqlComments(stmt);
        if (destructiveVerbRe.match(head).hasMatch())
            plan.hasDestructiveOrDdl = true;
        plan.statements.append(stmt);
    }

    plan.valid = !plan.statements.isEmpty();
    if (!plan.valid) {
        plan.warning = QStringLiteral("所选列中没有可执行的非空 SQL 语句。");
    } else if (plan.truncated && plan.hasDestructiveOrDdl) {
        plan.warning = QStringLiteral("生成的动态 SQL 已超出批处理上限并被截断，且包含 DDL 或写入修改语句，请确认后再执行。");
    } else if (plan.truncated) {
        plan.warning = quesail::trText(QStringLiteral("生成的动态 SQL 已超出批处理上限（%1 条），仅保留前部语句。")).arg(plan.statements.size());
    } else if (plan.hasDestructiveOrDdl) {
        plan.warning = QStringLiteral("结果集中包含 DDL 或变更语句，建议逐条核对后再批量执行。");
    }
    return plan;
}

QString formatServerDiagnosticNotice(const ServerDiagnosticNotice& notice) {
    QStringList lines;
    const QString sev = notice.severity.trimmed();
    const QString state = notice.sqlState.trimmed();
    const QString msg = notice.message.trimmed();

    QString header;
    if (!sev.isEmpty() && !state.isEmpty())
        header = QStringLiteral("[%1 %2]").arg(sev, state);
    else if (!sev.isEmpty())
        header = QStringLiteral("[%1]").arg(sev);
    else if (!state.isEmpty())
        header = QStringLiteral("[%1]").arg(state);

    if (!header.isEmpty() && !msg.isEmpty())
        lines << (header + QLatin1Char(' ') + msg);
    else if (!header.isEmpty())
        lines << header;
    else if (!msg.isEmpty())
        lines << msg;

    auto appendField = [&](const QString& label, const QString& value) {
        const QString v = value.trimmed();
        if (!v.isEmpty())
            lines << (label + QStringLiteral(": ") + v);
    };
    appendField(QStringLiteral("Detail"), notice.detail);
    appendField(QStringLiteral("Hint"), notice.hint);
    appendField(QStringLiteral("Position"), notice.position);
    appendField(QStringLiteral("Where"), notice.whereClause);
    appendField(QStringLiteral("Context"), notice.context);

    QString formatted = lines.join(QLatin1Char('\n'));
    if (formatted.size() > 16384)
        formatted = formatted.left(16384) + QStringLiteral("\n...[truncated]");
    return formatted;
}

namespace {
QString stripAllSqlCommentsAndLiterals(const QString& sql) {
    QString out;
    out.reserve(sql.size());
    const int n = sql.size();
    int i = 0;
    while (i < n) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            i = (i + 1 < n) ? (i + 2) : n;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            ++i;
            while (i < n) {
                if (sql.at(i) == QLatin1Char('\'')) {
                    if (i + 1 < n && sql.at(i + 1) == QLatin1Char('\'')) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            out.append(QLatin1Char(' '));
            continue;
        }
        out.append(ch);
        ++i;
    }
    return out;
}
} // namespace

MultiTargetSqlPlan planMultiDatabaseSqlExecution(DatabaseKind /*kind*/,
                                                  const QString& sql,
                                                  const QVector<MultiTargetSqlTarget>& targets,
                                                  bool allowProductionWrites,
                                                  int maxTargets) {
    MultiTargetSqlPlan plan;
    const QString cleaned = stripAllSqlCommentsAndLiterals(sql).trimmed();
    if (cleaned.isEmpty() || targets.isEmpty())
        return plan;

    static const QRegularExpression kWriteVerbRe(
        QStringLiteral("\\b(?:INSERT|UPDATE|DELETE|MERGE|UPSERT|REPLACE|DROP|TRUNCATE|ALTER|CREATE|GRANT|REVOKE|CALL|EXEC|EXECUTE)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const bool isWriteSql = kWriteVerbRe.match(cleaned).hasMatch();

    const int cap = qBound(1, maxTargets, 500);
    const int limit = qMin(targets.size(), cap);
    plan.targetCount = limit;

    for (int i = 0; i < limit; ++i) {
        const MultiTargetSqlTarget& target = targets.at(i);
        if (target.databaseName.trimmed().isEmpty()) {
            ++plan.blockedTargets;
            plan.blockedReasons << quesail::trText(QStringLiteral("目标节点 #%1 缺少数据库名称。")).arg(i + 1);
            continue;
        }
        if (isWriteSql && target.readOnly) {
            ++plan.blockedTargets;
            plan.blockedReasons << quesail::trText(QStringLiteral("只读连接/数据库 `%1` 禁止执行写入或 DDL 语句。"))
                                       .arg(target.databaseName);
            continue;
        }
        if (isWriteSql && target.isProduction && !allowProductionWrites) {
            ++plan.blockedTargets;
            plan.blockedReasons << quesail::trText(QStringLiteral("生产库 `%1` 需要开启生产写入确认后才允许批量执行。"))
                                       .arg(target.databaseName);
            continue;
        }
        plan.runnableTargets.append(target);
    }

    if (targets.size() > cap) {
        plan.blockedTargets += (targets.size() - cap);
        plan.blockedReasons << quesail::trText(QStringLiteral("多库目标数量超过上限（%1），超出部分已被拦截。")).arg(cap);
    }

    plan.allowed = !plan.runnableTargets.isEmpty();
    plan.requiresConfirmation = isWriteSql || plan.runnableTargets.size() > 1;
    return plan;
}

PgDoBlockTransactionCheck inspectPostgresDoBlockTransactions(const QString& sql) {
    PgDoBlockTransactionCheck check;
    const int n = sql.size();
    int i = 0;

    auto matchDollarTag = [&](int pos, QString& tagOut) -> bool {
        if (pos >= n || sql.at(pos) != QLatin1Char('$'))
            return false;
        int j = pos + 1;
        while (j < n && (sql.at(j).isLetterOrNumber() || sql.at(j) == QLatin1Char('_')))
            ++j;
        if (j < n && sql.at(j) == QLatin1Char('$')) {
            tagOut = sql.mid(pos, j - pos + 1);
            return true;
        }
        return false;
    };

    static const QRegularExpression kTxnCtrlRe(
        QStringLiteral("\\b(?:COMMIT|ROLLBACK|SAVEPOINT)\\b"),
        QRegularExpression::CaseInsensitiveOption);

    bool pendingDoHeader = false;
    while (i < n) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            i = (i + 1 < n) ? (i + 2) : n;
            continue;
        }
        if (ch == QLatin1Char('$')) {
            QString tag;
            if (matchDollarTag(i, tag)) {
                const int bodyStart = i + tag.size();
                const int closePos = sql.indexOf(tag, bodyStart);
                const int bodyEnd = (closePos >= 0) ? closePos : n;
                const QString body = sql.mid(bodyStart, bodyEnd - bodyStart);
                if (pendingDoHeader) {
                    ++check.doBlockCount;
                    const QString strippedBody = stripAllSqlCommentsAndLiterals(body);
                    if (kTxnCtrlRe.match(strippedBody).hasMatch())
                        check.containsInternalTransactionControl = true;
                    pendingDoHeader = false;
                }
                i = (closePos >= 0) ? (closePos + tag.size()) : n;
                continue;
            }
        }
        if (ch == QLatin1Char('\'')) {
            const int litStart = i + 1;
            ++i;
            QString body;
            while (i < n) {
                if (sql.at(i) == QLatin1Char('\'')) {
                    if (i + 1 < n && sql.at(i + 1) == QLatin1Char('\'')) {
                        body.append(QLatin1Char('\''));
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                body.append(sql.at(i));
                ++i;
            }
            Q_UNUSED(litStart);
            if (pendingDoHeader) {
                ++check.doBlockCount;
                const QString strippedBody = stripAllSqlCommentsAndLiterals(body);
                if (kTxnCtrlRe.match(strippedBody).hasMatch())
                    check.containsInternalTransactionControl = true;
                pendingDoHeader = false;
            }
            continue;
        }
        if (ch.isLetter() || ch == QLatin1Char('_')) {
            const int start = i;
            while (i < n && (sql.at(i).isLetterOrNumber() || sql.at(i) == QLatin1Char('_')))
                ++i;
            const QString word = sql.mid(start, i - start).toUpper();
            if (word == QLatin1String("DO")) {
                pendingDoHeader = true;
            } else if (word != QLatin1String("LANGUAGE") && word != QLatin1String("PLPGSQL")) {
                pendingDoHeader = false;
            }
            continue;
        }
        if (!ch.isSpace() && ch != QLatin1Char(';')) {
            pendingDoHeader = false;
        } else if (ch == QLatin1Char(';')) {
            pendingDoHeader = false;
        }
        ++i;
    }

    if (check.doBlockCount >= 1 && check.containsInternalTransactionControl) {
        check.requiresAutocommitPerBlock = true;
        check.warning = quesail::trText(QStringLiteral(
            "检测到 %1 个含内部 COMMIT/ROLLBACK 的 PostgreSQL DO 块，建议按语句拆分为独立自动提交模式执行（避免触发 2D000 错误）。"))
                            .arg(check.doBlockCount);
    }
    return check;
}

QString buildTransactionCommitModeSql(DatabaseKind kind, TransactionCommitMode mode) {
    const bool manual = (mode == TransactionCommitMode::ManualCommit);
    if (isMySqlFamily(kind))
        return manual ? QStringLiteral("SET autocommit = 0;") : QStringLiteral("SET autocommit = 1;");
    if (kind == DatabaseKind::SQLServer) {
        return manual ? QStringLiteral("SET IMPLICIT_TRANSACTIONS ON;")
                      : QStringLiteral("SET IMPLICIT_TRANSACTIONS OFF;");
    }
    if (kind == DatabaseKind::PostgreSQL || usesPostgresCompatibleSql(kind) ||
        isDistributedPostgres(kind) || kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb) {
        return manual ? QStringLiteral("BEGIN;") : QStringLiteral("COMMIT;");
    }
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng || kind == DatabaseKind::OceanBaseOracle)
        return manual ? QStringLiteral("-- Manual commit enabled (explicit COMMIT/ROLLBACK)")
                      : QStringLiteral("COMMIT;");
    return {};
}

SessionTransactionState resolveDisplayedTransactionState(TransactionCommitMode configuredMode,
                                                        bool serverReportedAutocommit,
                                                        bool inActiveTransaction,
                                                        int uncommittedWriteCount) {
    SessionTransactionState state;
    Q_UNUSED(serverReportedAutocommit);
    state.configuredMode = configuredMode;
    state.uncommittedWriteCount = qMax(0, uncommittedWriteCount);
    state.inActiveTransaction = inActiveTransaction ||
                                (configuredMode == TransactionCommitMode::ManualCommit &&
                                 state.uncommittedWriteCount > 0);

    if (configuredMode == TransactionCommitMode::ManualCommit) {
        if (state.inActiveTransaction) {
            state.statusLabel = quesail::trText(QStringLiteral("手动提交（事务进行中，待提交 %1 笔）"))
                                    .arg(state.uncommittedWriteCount);
        } else {
            state.statusLabel = QStringLiteral("手动提交（空闲）");
        }
    } else {
        state.statusLabel = state.inActiveTransaction
                                ? QStringLiteral("自动提交（显式事务进行中）")
                                : QStringLiteral("自动提交");
    }
    return state;
}

QString buildPostgresMetadataLockSafePrefix(int lockTimeoutMs, int statementTimeoutMs) {
    const int boundedLock = qBound(100, lockTimeoutMs, 60000);
    const int boundedStmt = qBound(100, statementTimeoutMs, 300000);
    return QStringLiteral("SET LOCAL lock_timeout = '%1ms';\nSET LOCAL statement_timeout = '%2ms';")
        .arg(boundedLock)
        .arg(boundedStmt);
}

TransactionCommitMode enforceProductionDefaultCommitMode(
    ConnectionEnvironment environment,
    std::optional<TransactionCommitMode> explicitOverride) {
    if (explicitOverride.has_value())
        return *explicitOverride;
    if (environment == ConnectionEnvironment::Production)
        return TransactionCommitMode::ManualCommit;
    return TransactionCommitMode::AutoCommit;
}

QVector<ServerExecutionWarning> extractServerExecutionWarnings(
    DatabaseKind kind,
    const QStringList& rawServerMessages) {
    Q_UNUSED(kind);
    QVector<ServerExecutionWarning> out;
    for (const QString& raw : rawServerMessages) {
        const QString msg = raw.trimmed();
        if (msg.isEmpty())
            continue;

        if (msg.startsWith(QLatin1String("WARNING:"), Qt::CaseInsensitive) ||
            msg.startsWith(QLatin1String("NOTICE:"), Qt::CaseInsensitive)) {
            const int colon = msg.indexOf(QLatin1Char(':'));
            out.append({msg.left(colon).toUpper(), msg.mid(colon + 1).trimmed(), true});
        } else if (msg.contains(QLatin1String("ORA-24344"), Qt::CaseInsensitive)) {
            out.append({QStringLiteral("ORA-24344"), msg, true});
        } else if (msg.startsWith(QLatin1String("Warning"), Qt::CaseInsensitive) ||
                   msg.startsWith(QLatin1String("Note"), Qt::CaseInsensitive) ||
                   msg.contains(QLatin1String("Level 10"), Qt::CaseInsensitive)) {
            out.append({QStringLiteral("WARN"), msg, true});
        }
    }
    return out;
}

QString buildRollbackToSavepointSql(DatabaseKind kind, const QString& savepointName) {
    QString sp = savepointName.trimmed();
    if (sp.isEmpty() || sp.contains(QChar::Null))
        return {};
    for (const QChar ch : sp) {
        if (!ch.isLetterOrNumber() && ch != QLatin1Char('_'))
            return {};
    }
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("ROLLBACK TRANSACTION [%1];").arg(sp);
    if (isMySqlFamily(kind))
        return QStringLiteral("ROLLBACK TO SAVEPOINT `%1`;").arg(sp);
    return QStringLiteral("ROLLBACK TO SAVEPOINT \"%1\";").arg(sp);
}

TransactionBoundaryAction classifyTransactionControlStatement(const QString& sql) {
    QString s = sql.trimmed();
    // Skip leading -- line comments and /* */ block comments
    while (!s.isEmpty()) {
        if (s.startsWith(QStringLiteral("--"))) {
            const int nl = s.indexOf(QLatin1Char('\n'));
            s = (nl < 0) ? QString() : s.mid(nl + 1).trimmed();
        } else if (s.startsWith(QStringLiteral("/*"))) {
            const int end = s.indexOf(QStringLiteral("*/"), 2);
            s = (end < 0) ? QString() : s.mid(end + 2).trimmed();
        } else {
            break;
        }
    }
    while (s.endsWith(QLatin1Char(';')))
        s.chop(1);
    const QString upper = s.simplified().toUpper();
    if (upper.isEmpty())
        return TransactionBoundaryAction::None;

    if (upper.startsWith(QLatin1String("ROLLBACK TO ")) ||
        upper.startsWith(QLatin1String("ROLLBACK WORK TO ")) ||
        upper.startsWith(QLatin1String("ROLLBACK TRANSACTION "))) {
        return TransactionBoundaryAction::RollbackToSavepoint;
    }
    if (upper == QLatin1String("ROLLBACK") ||
        upper == QLatin1String("ROLLBACK WORK") ||
        upper == QLatin1String("ROLLBACK TRANSACTION")) {
        return TransactionBoundaryAction::Rollback;
    }
    if (upper == QLatin1String("COMMIT") ||
        upper == QLatin1String("COMMIT WORK") ||
        upper == QLatin1String("COMMIT TRANSACTION") ||
        upper == QLatin1String("END") ||
        upper == QLatin1String("END TRANSACTION")) {
        return TransactionBoundaryAction::Commit;
    }
    if (upper == QLatin1String("BEGIN") ||
        upper == QLatin1String("BEGIN WORK") ||
        upper == QLatin1String("BEGIN TRANSACTION") ||
        upper.startsWith(QLatin1String("START TRANSACTION"))) {
        return TransactionBoundaryAction::Begin;
    }
    if (upper.startsWith(QLatin1String("SAVEPOINT ")) ||
        upper.startsWith(QLatin1String("SAVE TRANSACTION "))) {
        return TransactionBoundaryAction::Savepoint;
    }
    return TransactionBoundaryAction::None;
}

bool shouldUseAutoCommitForReadOnlyTableBrowse(bool userDisabledAutoCommit,
                                              bool isPureReadBrowse) {
    Q_UNUSED(userDisabledAutoCommit);
    return isPureReadBrowse;
}

bool requiresSafeModeUnlockForStatement(const QString& sql) {
    QString s = sql.trimmed();
    while (!s.isEmpty()) {
        if (s.startsWith(QStringLiteral("--")) || s.startsWith(QLatin1Char('#'))) {
            const int nl = s.indexOf(QLatin1Char('\n'));
            s = (nl < 0) ? QString() : s.mid(nl + 1).trimmed();
        } else if (s.startsWith(QStringLiteral("/*"))) {
            const int end = s.indexOf(QStringLiteral("*/"), 2);
            s = (end < 0) ? QString() : s.mid(end + 2).trimmed();
        } else {
            break;
        }
    }
    if (s.isEmpty())
        return false;

    int sp = 0;
    while (sp < s.size() && (s.at(sp).isLetterOrNumber() || s.at(sp) == QLatin1Char('_')))
        ++sp;
    const QString firstKw = s.left(sp).toUpper();
    if (firstKw == QLatin1String("SELECT") || firstKw == QLatin1String("EXPLAIN") ||
        firstKw == QLatin1String("SHOW") || firstKw == QLatin1String("DESCRIBE") ||
        firstKw == QLatin1String("DESC") || firstKw == QLatin1String("PRAGMA") ||
        firstKw == QLatin1String("VALUES")) {
        return false;
    }
    if (firstKw == QLatin1String("WITH")) {
        const QString upper = s.toUpper();
        if (!upper.contains(QLatin1String(" INSERT ")) &&
            !upper.contains(QLatin1String(" UPDATE ")) &&
            !upper.contains(QLatin1String(" DELETE ")) &&
            !upper.contains(QLatin1String(" MERGE "))) {
            return false;
        }
    }
    return true;
}

bool isReadOnlyPostgresCteQuery(const QString& sql) {
    const QString s = sql.trimmed();
    if (s.isEmpty())
        return false;
    static const QRegularExpression startsWithWithRe(
        QStringLiteral("^WITH\\b"), QRegularExpression::CaseInsensitiveOption);
    if (!startsWithWithRe.match(s).hasMatch())
        return false;
    static const QRegularExpression dmlKeywordRe(
        QStringLiteral("\\b(?:INSERT|UPDATE|DELETE|MERGE)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return !dmlKeywordRe.match(s).hasMatch();
}

QString formatStableRollbackTimerLabel(qint64 elapsedMs) {
    const qint64 safeSec = qMax<qint64>(0, elapsedMs / 1000);
    const qint64 hours = safeSec / 3600;
    const qint64 mins = (safeSec % 3600) / 60;
    const qint64 secs = safeSec % 60;
    if (hours > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hours, 2, 10, QLatin1Char('0'))
            .arg(mins, 2, 10, QLatin1Char('0'))
            .arg(secs, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(mins, 2, 10, QLatin1Char('0'))
        .arg(secs, 2, 10, QLatin1Char('0'));
}

bool isValidPostgresDefaultPrivilegesDdl(const QString& sql) {
    static const QRegularExpression re(
        QStringLiteral("^\\s*ALTER\\s+DEFAULT\\s+PRIVILEGES\\b"
                       "(?:\\s+FOR\\s+(?:ROLE|USER)\\s+.+?)?"
                       "(?:\\s+IN\\s+SCHEMA\\s+.+?)?"
                       "\\s+(?:GRANT|REVOKE)\\s+.+"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    return re.match(sql.trimmed()).hasMatch();
}

bool shouldSkipImplicitTransactionOpen(DatabaseKind kind, const QString& sql) {
    if (kind != DatabaseKind::Dameng && kind != DatabaseKind::OceanBaseOracle &&
        kind != DatabaseKind::Oracle && kind != DatabaseKind::Kingbase &&
        kind != DatabaseKind::GaussDb && kind != DatabaseKind::OpenGauss) {
        return false;
    }
    QString trimmed = sql.trimmed();
    while (trimmed.startsWith(QLatin1String("--")) || trimmed.startsWith(QLatin1String("/*"))) {
        if (trimmed.startsWith(QLatin1String("--"))) {
            const int nl = trimmed.indexOf(QLatin1Char('\n'));
            if (nl < 0)
                return true;
            trimmed = trimmed.mid(nl + 1).trimmed();
        } else {
            const int end = trimmed.indexOf(QLatin1String("*/"));
            if (end < 0)
                return false;
            trimmed = trimmed.mid(end + 2).trimmed();
        }
    }
    const QString upper = trimmed.toUpper();
    if (upper.startsWith(QLatin1String("SELECT")) || upper.startsWith(QLatin1String("SHOW")) ||
        upper.startsWith(QLatin1String("EXPLAIN")) || upper.startsWith(QLatin1String("DESCRIBE")) ||
        upper.startsWith(QLatin1String("DESC "))) {
        static const QRegularExpression selectIntoRe(QStringLiteral("\\bSELECT\\b.+\\bINTO\\b"),
                                                     QRegularExpression::CaseInsensitiveOption);
        return !selectIntoRe.match(trimmed).hasMatch();
    }
    if (upper.startsWith(QLatin1String("WITH")))
        return isReadOnlyPostgresCteQuery(trimmed);
    return false;
}

QString rewriteSelectRowLimitForDialect(DatabaseKind kind, const QString& selectSql, int limit) {
    const QString sql = selectSql.trimmed();
    if (sql.isEmpty() || limit <= 0)
        return sql;
    if (kind == DatabaseKind::Teradata || kind == DatabaseKind::SQLServer) {
        static const QRegularExpression trailingLimitRe(
            QStringLiteral("\\s+LIMIT\\s+\\d+(?:\\s+OFFSET\\s+\\d+)?\\s*;?\\s*$"),
            QRegularExpression::CaseInsensitiveOption);
        QString cleaned = sql;
        cleaned.remove(trailingLimitRe);
        if (cleaned.endsWith(QLatin1Char(';')))
            cleaned.chop(1);
        cleaned = cleaned.trimmed();
        static const QRegularExpression selectTopRe(
            QStringLiteral("^SELECT\\s+(?:TOP\\s+\\d+|DISTINCT|ALL)"),
            QRegularExpression::CaseInsensitiveOption);
        if (selectTopRe.match(cleaned).hasMatch()) {
            if (cleaned.startsWith(QLatin1String("SELECT DISTINCT"), Qt::CaseInsensitive)) {
                return QStringLiteral("SELECT DISTINCT TOP %1 %2;")
                    .arg(limit)
                    .arg(cleaned.mid(15).trimmed());
            }
            return cleaned + QLatin1Char(';');
        }
        if (cleaned.startsWith(QLatin1String("SELECT"), Qt::CaseInsensitive))
            return QStringLiteral("SELECT TOP %1 %2;").arg(limit).arg(cleaned.mid(6).trimmed());
    }
    return sql;
}

bool isQueryInterruptedByUserError(DatabaseKind kind, const QString& errorText) {
    Q_UNUSED(kind);
    const QString u = errorText.trimmed().toUpper();
    return u.contains(QLatin1String("1317")) ||
           u.contains(QLatin1String("QUERY EXECUTION WAS INTERRUPTED")) ||
           u.contains(QLatin1String("57014")) ||
           u.contains(QLatin1String("ORA-01013")) ||
           u.contains(QLatin1String("USER REQUESTED CANCEL"));
}

QString deriveResultTabTitleFromStatement(const QString& sql, int fallbackIndex) {
    static const QRegularExpression fromRe(
        QStringLiteral("\\bFROM\\s+(?:[`\"\\[]?([A-Za-z0-9_$#]+)[`\"\\]]?\\.)?[`\"\\[]?([A-Za-z0-9_$#]+)[`\"\\]]?\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = fromRe.match(sql);
    if (m.hasMatch()) {
        const QString tbl = m.captured(2).trimmed();
        if (!tbl.isEmpty())
            return tbl;
    }
    return QStringLiteral("Result %1").arg(qMax(1, fallbackIndex));
}
} // namespace quesail

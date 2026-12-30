#include "quesail/object_dependencies.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_types.hpp"
#include "quesail/object_management.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql.hpp"
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;
constexpr int maxDependencyEdges = 4000;
constexpr qint64 maxDefinitionBytes = 8 * 1024 * 1024;
constexpr qint64 maxDependencyBytes = 24 * 1024 * 1024;

struct Cancelled final : std::runtime_error {
    Cancelled() : std::runtime_error("已停止") {}
};

QString fold(const QString &value) { return value.toCaseFolded(); }

QString textLiteral(QString value) {
    value.replace('\'', "''");
    return '\'' + value + '\'';
}

QString identifier(QString value, K driver) { return quoteIdentifier(value, driver); }

bool sameText(const QString &left, const QString &right) {
    return fold(left) == fold(right);
}

bool isRelationKind(const QString &kind) {
    return kind == "table" || kind == "view" || kind == "materializedView" || kind == "external";
}

bool isRoutineKind(const QString &kind) {
    return kind == "function" || kind == "procedure" || kind == "package" || kind == "packageBody";
}

QString kindFromSqlType(QString type) {
    static const QHash<QString, QString> kMap{
        {"view", "view"}, {"materialized view", "materializedView"}, {"materializedview", "materializedView"},
        {"table", "table"}, {"base table", "table"}, {"foreign table", "table"}, {"partitioned table", "table"},
        {"external table", "table"}, {"synonym", "synonym"}, {"procedure", "procedure"},
        {"function", "function"}, {"scalar function", "function"}, {"table function", "function"},
        {"aggregate function", "function"}, {"window function", "function"}, {"trigger", "trigger"},
        {"sequence", "sequence"}, {"generator", "sequence"}, {"package", "package"},
        {"package body", "packageBody"}, {"packagebody", "packageBody"}, {"index", "index"}};
    return kMap.value(fold(type.trimmed()), QStringLiteral("object"));
}

QStringList variantStrings(const QVariant &value) {
    QStringList out;
    const auto list = value.toList();
    if (!list.isEmpty() || value.userType() == QMetaType::QVariantList) {
        for (const auto &item : list) out << item.toString();
        return out;
    }
    auto text = value.toString().trimmed();
    if (text.startsWith('[') && text.endsWith(']')) {
        text = text.mid(1, text.size() - 2);
        if (text.trimmed().isEmpty()) return out;
        for (auto part : text.split(',')) {
            part = part.trimmed();
            if (part.size() >= 2 && ((part.startsWith('\'') && part.endsWith('\'')) ||
                                     (part.startsWith('"') && part.endsWith('"'))))
                part = part.mid(1, part.size() - 2);
            out << part;
        }
    } else if (!text.isEmpty()) {
        out << text;
    }
    return out;
}

struct Token {
    QString text;
    sql::TokenKind kind;
    bool word = false, identifier = false, symbol = false;
    bool quoted = false;
};

QString unquoteIdentifier(QString text, QChar opening) {
    if (opening == '[') {
        text.replace("]]", "]");
        return text;
    }
    const QString doubled = QString(opening) + opening;
    text.replace(doubled, QString(opening));
    return text;
}

QVector<Token> lexDependencyTokens(const QString &sql, K driver, int depth = 0) {
    QVector<Token> out;
    if (sql.trimmed().isEmpty() || depth > 3) return out;
    const auto bytes = sql.toUtf8();
    const auto lexical = sql::lex(std::string_view(bytes.constData(), size_t(bytes.size())),
                                  scriptDialect(driver));
    for (const auto &token : lexical.tokens) {
        if (token.kind == sql::TokenKind::Comment) continue;
        const auto begin = int(token.begin), end = int(token.end);
        if (begin < 0 || end <= begin || end > bytes.size()) continue;
        if (token.kind == sql::TokenKind::String) {
            const auto raw = QString::fromUtf8(bytes.constData() + begin, end - begin);
            // PostgreSQL, Snowflake and H2 procedure bodies are commonly dollar
            // quoted. Parse those bodies as SQL so references inside are found.
            if (raw.startsWith('$')) {
                const auto first = raw.indexOf('$', 1);
                if (first > 0) {
                    const auto tag = raw.left(first + 1);
                    if (raw.size() > tag.size() * 2 && raw.endsWith(tag)) {
                        const auto body = raw.mid(tag.size(), raw.size() - tag.size() * 2);
                        out += lexDependencyTokens(body, driver, depth + 1);
                    }
                }
            }
            continue;
        }
        if (token.kind == sql::TokenKind::Number) continue;
        Token item;
        item.kind = token.kind;
        item.text = QString::fromUtf8(bytes.constData() + begin, end - begin);
        item.word = token.kind == sql::TokenKind::Word;
        item.identifier = token.kind == sql::TokenKind::Identifier;
        item.symbol = token.kind == sql::TokenKind::Symbol;
        item.quoted = item.identifier && item.text.size() >= 2 &&
            (item.text.startsWith('"') || item.text.startsWith('`') || item.text.startsWith('['));
        out << item;
    }
    return out;
}

bool keywordIs(const Token &token, const char *keyword) {
    return token.word && token.text.compare(QLatin1String(keyword), Qt::CaseInsensitive) == 0;
}

bool isNameToken(const Token &token) { return token.word || token.identifier; }

QString namePart(const Token &token) {
    if (!token.identifier) return token.text;
    const QChar opening = token.text.front();
    auto raw = token.text;
    if (raw.size() >= 2) raw = raw.mid(1, raw.size() - 2);
    raw = unquoteIdentifier(raw, opening);
    return raw;
}

QSet<QString> dependencyCteNames(const QVector<Token> &tokens) {
    QSet<QString> names;
    const auto skipBalanced = [&](int &index) {
        if (index >= tokens.size() || !tokens[index].symbol || tokens[index].text != "(") return false;
        int depth = 0;
        for (; index < tokens.size(); ++index) {
            if (!tokens[index].symbol) continue;
            if (tokens[index].text == "(") ++depth;
            else if (tokens[index].text == ")") {
                --depth;
                if (depth == 0) { ++index; return true; }
            }
        }
        return false;
    };
    for (int i = 0; i < tokens.size(); ++i) {
        if (!keywordIs(tokens[i], "WITH")) continue;
        int j = i + 1;
        if (j < tokens.size() && keywordIs(tokens[j], "RECURSIVE")) ++j;
        while (j < tokens.size()) {
            if (!isNameToken(tokens[j])) break;
            const auto name = namePart(tokens[j]);
            ++j;
            if (j < tokens.size() && tokens[j].symbol && tokens[j].text == "(") {
                if (!skipBalanced(j)) break;
            }
            if (j >= tokens.size() || !keywordIs(tokens[j], "AS")) break;
            ++j;
            while (j < tokens.size() && (keywordIs(tokens[j], "NOT") || keywordIs(tokens[j], "MATERIALIZED"))) ++j;
            if (j < tokens.size() && tokens[j].symbol && tokens[j].text == "(") {
                // The CTE body is not skipped: references inside it are real.
                int bodyEnd = j;
                if (!skipBalanced(bodyEnd)) break;
                names.insert(fold(name));
                j = bodyEnd;
                if (j < tokens.size() && tokens[j].symbol && tokens[j].text == ",") { ++j; continue; }
                break;
            }
            break;
        }
    }
    return names;
}

struct ParsedName {
    QStringList parts;
    int next = 0;
    bool functionCall = false;
};

bool readName(const QVector<Token> &tokens, int index, K driver, ParsedName &parsed) {
    if (index >= tokens.size() || !isNameToken(tokens[index])) return false;
    const auto first = tokens[index];
    auto parts = QStringList{namePart(first)};
    int next = index + 1;
    // BigQuery backtick paths quote the whole project.dataset.table path.
    if (first.identifier && first.text.startsWith('`') &&
        scriptDialect(driver) == sql::Dialect::GoogleSql) {
        parts = namePart(first).split('.');
    }
    while (next + 1 < tokens.size() && tokens[next].symbol && tokens[next].text == "." &&
           isNameToken(tokens[next + 1])) {
        parts << namePart(tokens[next + 1]);
        next += 2;
    }
    if (parts.isEmpty()) return false;
    parsed.parts = parts;
    parsed.next = next;
    return true;
}

QStringList resolvedParts(const ParsedName &parsed, const QString &defaultSchema) {
    if (parsed.parts.size() >= 3)
        return {parsed.parts.at(parsed.parts.size() - 3), parsed.parts.at(parsed.parts.size() - 2),
                parsed.parts.at(parsed.parts.size() - 1)};
    if (parsed.parts.size() == 2)
        return {QString{}, parsed.parts.at(0), parsed.parts.at(1)};
    return {QString{}, defaultSchema, parsed.parts.at(0)};
}

} // namespace

QString catalogDependencyObjectLabel(const CatalogDependencyObject &object) {
    if (object.object.isEmpty()) return object.kind;
    if (!object.schema.isEmpty() && (object.database.isEmpty() || !sameText(object.schema, object.database)))
        return object.schema + "." + object.object;
    if (!object.database.isEmpty()) return object.database + "." + object.object;
    return object.object;
}

QString catalogDependencyLocation(const CatalogDependencyObject &object) {
    QStringList parts;
    if (!object.database.isEmpty()) parts << object.database;
    if (!object.schema.isEmpty() && !sameText(object.schema, object.database)) parts << object.schema;
    if (!object.container.isEmpty()) parts << object.container;
    return parts.join(QStringLiteral(" · "));
}

bool catalogDependencyMatches(const CatalogDependencyObject &object,
                              const CatalogDependencyObject &focus) {
    if (!sameText(object.object, focus.object)) return false;
    if (!object.schema.isEmpty() && !focus.schema.isEmpty() && !sameText(object.schema, focus.schema))
        return false;
    if (!object.database.isEmpty() && !focus.database.isEmpty() &&
        !sameText(object.database, focus.database))
        return false;
    if (!object.container.isEmpty() && !focus.container.isEmpty() &&
        !sameText(object.container, focus.container))
        return false;
    if (!focus.kind.isEmpty() && !object.kind.isEmpty()) {
        if (focus.kind == "trigger" || object.kind == "trigger")
            return focus.kind == object.kind;
        if (isRelationKind(focus.kind) && isRelationKind(object.kind)) return true;
        if (isRoutineKind(focus.kind) && isRoutineKind(object.kind)) return true;
        if (focus.kind != object.kind) return false;
    }
    return true;
}

bool supportsObjectDependencies(DatabaseKind driver, const QString &kind) {
    if (driver == K::Unknown || driver == K::Ssh || isCommandDatabase(driver) ||
        isGraphDatabase(driver) || isHttpMetadataService(driver))
        return false;
    if (kind == "table" || kind == "view" || kind == "materializedView" || kind == "function" ||
        kind == "procedure" || kind == "trigger" || kind == "sequence" || kind == "package" ||
        kind == "packageBody" || kind == "synonym" || kind == "streamSource" || kind == "streamSink" ||
        kind == "externalTable")
        return true;
    return false;
}

bool supportsDependencyGraph(DatabaseKind driver) {
    return driver != K::Unknown && driver != K::Ssh && !isCommandDatabase(driver) &&
        !isGraphDatabase(driver) && !isHttpMetadataService(driver);
}

QVector<CatalogDependencyReference> extractCatalogDependencyReferences(
    const QString &sql, DatabaseKind driver, const QString &defaultSchema) {
    QVector<CatalogDependencyReference> out;
    const auto tokens = lexDependencyTokens(sql, driver);
    if (tokens.isEmpty()) return out;
    const auto ctes = dependencyCteNames(tokens);
    QSet<QString> seen;
    static const QSet<QString> modifiers{
        "only", "lateral", "table", "final", "recursive", "materialized"};
    static const QSet<QString> terminators{
        "where", "group", "having", "order", "limit", "offset", "union", "except",
        "intersect", "returning", "on", "using", "set", "values", "from", "join",
        "inner", "left", "right", "full", "cross", "natural", "outer", "when", "then",
        "else", "end", "and", "or", "not", "for", "fetch", "window", "qualify",
        "connect", "start", "sample", "pivot", "unpivot", "lock", "option"};
    static const QSet<QString> expressionFunctions{
        "extract", "substring", "trim", "position", "overlay", "translate", "convert"};

    bool triggerDefinition = false;
    for (int i = 0; i + 1 < tokens.size(); ++i)
        if (keywordIs(tokens[i], "CREATE") && keywordIs(tokens[i + 1], "TRIGGER")) {
            triggerDefinition = true;
            break;
        }
    if (!triggerDefinition)
        for (int i = 0; i + 2 < tokens.size(); ++i)
            if ((keywordIs(tokens[i], "CREATE") || keywordIs(tokens[i], "ALTER")) &&
                keywordIs(tokens[i + 1], "OR") && keywordIs(tokens[i + 2], "REPLACE")) {
                for (int j = i + 3; j + 1 < tokens.size(); ++j)
                    if (keywordIs(tokens[j], "TRIGGER")) { triggerDefinition = true; break; }
                break;
            }

    const auto add = [&](const ParsedName &parsed, bool allowFunctionCall, bool procedureCall) {
        const auto parts = resolvedParts(parsed, defaultSchema);
        if (parts.at(2).isEmpty()) return;
        if (parsed.parts.size() == 1) {
            static const QSet<QString> pseudo{"dual", "unnest", "generate_series", "json_table",
                "xmltable", "values", "table", "only", "lateral"};
            if (ctes.contains(fold(parts.at(2))) || pseudo.contains(fold(parts.at(2)))) return;
        }
        CatalogDependencyReference ref;
        ref.database = parts.at(0);
        ref.schema = parts.at(1);
        ref.object = parts.at(2);
        ref.procedureCall = procedureCall;
        ref.functionCall = allowFunctionCall &&
            (procedureCall || (parsed.next < tokens.size() && tokens[parsed.next].symbol &&
                               tokens[parsed.next].text == "("));
        const auto key = fold(ref.database) + QChar(0x1f) + fold(ref.schema) + QChar(0x1f) +
            fold(ref.object);
        if (seen.contains(key)) return;
        seen.insert(key);
        out << ref;
    };

    for (int i = 0; i < tokens.size(); ++i) {
        if (!tokens[i].word) continue;
        const auto keyword = fold(tokens[i].text);
        bool triggerOn = triggerDefinition && keyword == "on";
        const bool relationKeyword = keyword == "from" || keyword == "join" || keyword == "update" ||
            keyword == "into" || keyword == "references" || keyword == "using" ||
            keyword == "call" || keyword == "exec" || keyword == "execute";
        if (!relationKeyword && !triggerOn) continue;
        if (keyword == "update" && i > 0 && (keywordIs(tokens[i - 1], "ON") ||
                                             keywordIs(tokens[i - 1], "FOR")))
            continue;
        if (keyword == "update" && i + 1 < tokens.size() && tokens[i + 1].word &&
            QStringList{"CASCADE", "SET", "NO", "RESTRICT", "ACTION"}.contains(
                tokens[i + 1].text.toUpper()))
            continue;
        // EXTRACT(YEAR FROM col) is an expression, not a relation.
        if (keyword == "from" && i >= 2 && tokens[i - 1].symbol && tokens[i - 1].text == "(" &&
            tokens[i - 2].word && expressionFunctions.contains(fold(tokens[i - 2].text)))
            continue;
        int j = i + 1;
        while (j < tokens.size() && tokens[j].word && modifiers.contains(fold(tokens[j].text))) ++j;
        if (j >= tokens.size()) continue;
        if (tokens[j].symbol && tokens[j].text == "(") continue;
        ParsedName parsed;
        if (!readName(tokens, j, driver, parsed)) continue;
        if (parsed.parts.size() == 1 && terminators.contains(fold(parsed.parts.at(0)))) continue;
        const bool procedureCall = keyword == "call" || keyword == "exec" || keyword == "execute";
        add(parsed, keyword == "call" || keyword == "exec" || keyword == "execute" ||
            keyword == "from" || keyword == "join" || keyword == "using", procedureCall);
        if (keyword != "from" && keyword != "using") continue;
        // Continue through a FROM/USING relation list, including comma lists.
        int depth = 0;
        for (int k = parsed.next; k < tokens.size(); ++k) {
            if (tokens[k].symbol && tokens[k].text == "(") { ++depth; continue; }
            if (tokens[k].symbol && tokens[k].text == ")") {
                if (depth == 0) break;
                --depth;
                continue;
            }
            if (depth != 0) continue;
            if (tokens[k].symbol && tokens[k].text == ",") {
                int next = k + 1;
                while (next < tokens.size() && tokens[next].word &&
                       modifiers.contains(fold(tokens[next].text))) ++next;
                ParsedName item;
                if (readName(tokens, next, driver, item)) {
                    if (!(item.parts.size() == 1 && terminators.contains(fold(item.parts.at(0)))))
                        add(item, true, false);
                    k = item.next - 1;
                }
                continue;
            }
            if (tokens[k].word && terminators.contains(fold(tokens[k].text))) break;
            if (keywordIs(tokens[k], "JOIN")) {
                int next = k + 1;
                while (next < tokens.size() && tokens[next].word &&
                       modifiers.contains(fold(tokens[next].text))) ++next;
                ParsedName item;
                if (readName(tokens, next, driver, item)) {
                    if (!(item.parts.size() == 1 && terminators.contains(fold(item.parts.at(0)))))
                        add(item, true, false);
                    k = item.next - 1;
                }
            }
        }
    }
    return out;
}

namespace {
struct Collector {
    Collector(Database &database, const ConnectionProfile &profile, const Cancellation &cancel)
        : database(database), profile(profile), cancel(cancel) {}
    Database &database;
    const ConnectionProfile &profile;
    const Cancellation &cancel;
    QString scopeDatabase, scopeSchema;
    QVector<CatalogDependencyEdge> edges;
    QHash<QString, CatalogDependencyObject> knownFull, knownSchema, knownObject;
    QSet<QString> edgeKeys;
    QStringList warnings;
    CatalogDependencyObject focus;
    bool focusOnly = false;
    bool metadata = false, truncated = false, parsed = false;

    QString defaultDatabase() const {
        return scopeDatabase.isEmpty() ? profile.database : scopeDatabase;
    }
    void warn(const QString &text) {
        if (!text.isEmpty() && !warnings.contains(text)) warnings << text;
    }
};

void registerKnown(Collector &collector, const CatalogDependencyObject &object) {
    if (object.object.isEmpty()) return;
    const auto full = fold(object.database) + QChar(0x1f) + fold(object.schema) + QChar(0x1f) +
        fold(object.object);
    const auto schema = fold(object.schema) + QChar(0x1f) + fold(object.object);
    const auto plain = fold(object.object);
    const auto prefer = [](const CatalogDependencyObject &current, const CatalogDependencyObject &next) {
        return current.kind == "object" || current.kind.isEmpty() ||
            (current.kind == "table" && next.kind != "table" && next.kind != "object");
    };
    if (auto it = collector.knownFull.find(full); it == collector.knownFull.end() || prefer(*it, object))
        collector.knownFull[full] = object;
    if (auto it = collector.knownSchema.find(schema); it == collector.knownSchema.end() || prefer(*it, object))
        collector.knownSchema[schema] = object;
    if (auto it = collector.knownObject.find(plain); it == collector.knownObject.end() || prefer(*it, object))
        collector.knownObject[plain] = object;
}

CatalogDependencyObject resolveKind(Collector &collector, CatalogDependencyObject object) {
    if (object.object.isEmpty()) return object;
    const auto full = fold(object.database) + QChar(0x1f) + fold(object.schema) + QChar(0x1f) +
        fold(object.object);
    if (auto it = collector.knownFull.constFind(full); it != collector.knownFull.cend())
        object.kind = it->kind;
    else if (auto it = collector.knownSchema.constFind(fold(object.schema) + QChar(0x1f) +
                                                       fold(object.object));
             it != collector.knownSchema.cend())
        object.kind = it->kind;
    else if (object.schema.isEmpty())
        if (auto it = collector.knownObject.constFind(fold(object.object));
            it != collector.knownObject.cend())
            object.kind = it->kind;
    if (object.kind.isEmpty()) object.kind = "table";
    return object;
}

bool addEdge(Collector &collector, CatalogDependencyObject dependent,
             CatalogDependencyObject referenced, bool metadata, QString detail = {}) {
    if (dependent.object.isEmpty() || referenced.object.isEmpty()) return false;
    if (dependent.database.isEmpty()) dependent.database = collector.defaultDatabase();
    if (referenced.database.isEmpty()) referenced.database = dependent.database;
    if (referenced.schema.isEmpty() && dependent.database == referenced.database &&
        dependent.schema != referenced.schema && !dependent.schema.isEmpty() &&
        !sameText(dependent.schema, dependent.database))
        referenced.schema = dependent.schema;
    if (dependent.kind.isEmpty()) dependent.kind = "table";
    referenced = resolveKind(collector, referenced);
    registerKnown(collector, dependent);
    registerKnown(collector, referenced);
    const bool focusIsSys = isDependencySystemObject(collector.profile.driver, collector.focus);
    if (!focusIsSys && (isDependencySystemObject(collector.profile.driver, dependent) || isDependencySystemObject(collector.profile.driver, referenced)))
        return false;
    if (collector.focusOnly &&
        !catalogDependencyMatches(dependent, collector.focus) &&
        !catalogDependencyMatches(referenced, collector.focus))
        return false;
    if (dependent.database == referenced.database && dependent.schema == referenced.schema &&
        dependent.object == referenced.object && dependent.kind == referenced.kind &&
        dependent.container == referenced.container)
        return false;
    const auto key = fold(dependent.database) + QChar(0x1f) + fold(dependent.schema) + QChar(0x1f) +
        fold(dependent.object) + QChar(0x1f) + fold(dependent.container) + QChar(0x1e) +
        fold(referenced.database) + QChar(0x1f) + fold(referenced.schema) + QChar(0x1f) +
        fold(referenced.object) + QChar(0x1f) + fold(referenced.container);
    if (collector.edgeKeys.contains(key)) return false;
    if (collector.edges.size() >= maxDependencyEdges) {
        collector.truncated = true;
        return false;
    }
    collector.edgeKeys.insert(key);
    CatalogDependencyEdge edge;
    edge.dependent = dependent;
    edge.referenced = referenced;
    if (!detail.isEmpty()) edge.dependent.detail = detail;
    collector.edges << edge;
    collector.metadata = collector.metadata || metadata;
    return true;
}

void addRowEdge(Collector &collector, const QueryResult &rows, int rowIndex,
                int depKind, int depDatabase, int depSchema, int depName,
                int refKind, int refDatabase, int refSchema, int refName,
                bool metadata, const QString &detail = {}, const QString &depContainer = {},
                const QString &refContainer = {}) {
    if (rowIndex < 0 || rowIndex >= rows.rows.size()) return;
    const auto &row = rows.rows.at(rowIndex);
    const auto value = [&](int index) {
        return index >= 0 ? row.value(index).toString().trimmed() : QString{};
    };
    CatalogDependencyObject dependent;
    dependent.kind = depKind >= 0 ? kindFromSqlType(value(depKind)) : QStringLiteral("table");
    dependent.database = value(depDatabase);
    dependent.schema = value(depSchema);
    dependent.object = value(depName);
    dependent.container = depContainer;
    CatalogDependencyObject referenced;
    referenced.kind = refKind >= 0 ? kindFromSqlType(value(refKind)) : QStringLiteral("table");
    referenced.database = value(refDatabase);
    referenced.schema = value(refSchema);
    referenced.object = value(refName);
    referenced.container = refContainer;
    addEdge(collector, dependent, referenced, metadata, detail);
}

QueryResult runQuery(Collector &collector, const QString &sql, int maxRows = maxDependencyEdges,
                     qint64 maxBytes = maxDependencyBytes) {
    if (collector.cancel->load()) throw Cancelled();
    QueryLimits limits;
    limits.maxRows = maxRows;
    limits.maxBytes = maxBytes;
    limits.maxCellBytes = 1024 * 1024;
    auto result = collector.database.execute(sql, limits, collector.cancel);
    if (collector.cancel->load()) throw Cancelled();
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
    if (result.truncated) collector.truncated = true;
    if (result.cellTruncated)
        collector.warn("部分对象定义过长，依赖关系解析可能不完整。");
    return result;
}

std::optional<QueryResult> tryQuery(Collector &collector, const QString &sql,
                                    int maxRows = maxDependencyEdges,
                                    qint64 maxBytes = maxDependencyBytes) {
    try {
        return runQuery(collector, sql, maxRows, maxBytes);
    } catch (const Cancelled &) {
        throw;
    } catch (const std::exception &) {
        if (collector.cancel->load()) throw Cancelled();
        return std::nullopt;
    }
}

void addParsedDefinition(Collector &collector, CatalogDependencyObject dependent,
                         const QString &sql, const QString &defaultSchema) {
    if (sql.trimmed().isEmpty()) return;
    collector.parsed = true;
    for (const auto &reference : extractCatalogDependencyReferences(sql, collector.profile.driver,
                                                                   defaultSchema)) {
        CatalogDependencyObject referenced;
        referenced.kind = reference.procedureCall ? "procedure" :
            reference.functionCall ? "function" : "table";
        referenced.database = reference.database;
        referenced.schema = reference.schema;
        referenced.object = reference.object;
        addEdge(collector, dependent, referenced, false, "对象定义解析");
    }
}

void addTriggerTable(Collector &collector, const QString &schema, const QString &name,
                     const QString &tableSchema, const QString &tableName,
                     const QString &database = {}, bool metadata = true) {
    CatalogDependencyObject dependent;
    dependent.kind = "trigger";
    dependent.database = database;
    dependent.schema = schema;
    dependent.object = name;
    dependent.container = tableName;
    CatalogDependencyObject referenced;
    referenced.kind = "table";
    referenced.database = database;
    referenced.schema = tableSchema;
    referenced.object = tableName;
    addEdge(collector, dependent, referenced, metadata);
}

void parseInformationSchemaDefinitions(Collector &collector) {
    bool any = false;
    if (const auto views = tryQuery(collector,
            "SELECT TABLE_SCHEMA,TABLE_NAME,VIEW_DEFINITION FROM INFORMATION_SCHEMA.VIEWS", 2000)) {
        any = true;
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString(), name = row.value(1).toString();
            CatalogDependencyObject dependent{"view", {}, schema, name, {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (const auto routines = tryQuery(collector,
            "SELECT ROUTINE_SCHEMA,ROUTINE_NAME,ROUTINE_TYPE,ROUTINE_DEFINITION "
            "FROM INFORMATION_SCHEMA.ROUTINES", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : routines->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{kindFromSqlType(row.value(2).toString()), {}, schema,
                                             row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(3).toString(), schema);
        }
    }
    if (const auto triggers = tryQuery(collector,
            "SELECT TRIGGER_SCHEMA,TRIGGER_NAME,EVENT_OBJECT_SCHEMA,EVENT_OBJECT_TABLE,ACTION_STATEMENT "
            "FROM INFORMATION_SCHEMA.TRIGGERS", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : triggers->rows) {
            const auto schema = row.value(0).toString(), name = row.value(1).toString();
            const auto tableSchema = row.value(2).toString(), table = row.value(3).toString();
            addTriggerTable(collector, schema, name, tableSchema, table);
            CatalogDependencyObject dependent{"trigger", {}, schema, name, table, {}};
            addParsedDefinition(collector, dependent, row.value(4).toString(), schema);
        }
    }
    if (const auto keys = tryQuery(collector,
            "SELECT fk.TABLE_SCHEMA,fk.TABLE_NAME,pk.TABLE_SCHEMA,pk.TABLE_NAME "
            "FROM INFORMATION_SCHEMA.REFERENTIAL_CONSTRAINTS rc "
            "JOIN INFORMATION_SCHEMA.TABLE_CONSTRAINTS fk ON "
            "fk.CONSTRAINT_CATALOG=rc.CONSTRAINT_CATALOG AND "
            "fk.CONSTRAINT_SCHEMA=rc.CONSTRAINT_SCHEMA AND fk.CONSTRAINT_NAME=rc.CONSTRAINT_NAME "
            "JOIN INFORMATION_SCHEMA.TABLE_CONSTRAINTS pk ON "
            "pk.CONSTRAINT_CATALOG=rc.UNIQUE_CONSTRAINT_CATALOG AND "
            "pk.CONSTRAINT_SCHEMA=rc.UNIQUE_CONSTRAINT_SCHEMA AND "
            "pk.CONSTRAINT_NAME=rc.UNIQUE_CONSTRAINT_NAME "
            "WHERE fk.CONSTRAINT_TYPE='FOREIGN KEY'", 2000)) {
        any = true;
        for (const auto &row : keys->rows) {
            CatalogDependencyObject dependent{"table", {}, row.value(0).toString(),
                                             row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"table", {}, row.value(2).toString(),
                                              row.value(3).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (!any && collector.edges.isEmpty())
        collector.warn("此数据库未提供可读取的依赖目录，也未能读取对象定义。");
}

// ---------------------------------------------------------------- collectors

void collectSqlite(Collector &collector) {
    const QString schema = collector.scopeSchema.isEmpty() ? QStringLiteral("main") : collector.scopeSchema;
    const QString qschema = identifier(schema, K::SQLite);
    const auto where = QStringLiteral(" WHERE sql IS NOT NULL AND type IN ('table','view','trigger')");
    auto rows = tryQuery(collector, "SELECT type,name,tbl_name,sql FROM " + qschema + ".sqlite_schema" + where,
                         4000, maxDefinitionBytes);
    if (!rows) rows = tryQuery(collector, "SELECT type,name,tbl_name,sql FROM " + qschema + ".sqlite_master" + where,
                               4000, maxDefinitionBytes);
    if (!rows) { collector.warn("未能读取 SQLite 对象定义。"); return; }
    for (const auto &row : rows->rows) {
        const auto type = row.value(0).toString(), name = row.value(1).toString();
        if (name.startsWith("sqlite_")) continue;
        registerKnown(collector, {type, schema, schema, name, type == "trigger" ? row.value(2).toString() : QString{}, {}});
    }
    for (const auto &row : rows->rows) {
        const auto type = row.value(0).toString(), name = row.value(1).toString();
        const auto table = row.value(2).toString(), sql = row.value(3).toString();
        if (name.startsWith("sqlite_")) continue;
        if (type == "view") {
            addParsedDefinition(collector, {"view", schema, schema, name, {}, {}}, sql, schema);
        } else if (type == "trigger") {
            addTriggerTable(collector, schema, name, schema, table, schema, true);
            addParsedDefinition(collector, {"trigger", schema, schema, name, table, {}}, sql, schema);
        } else if (type == "table") {
            CatalogDependencyObject dep{"table", schema, schema, name, {}, {}};
            if (const auto fks = tryQuery(collector, "SELECT DISTINCT [table] FROM pragma_foreign_key_list(" +
                    textLiteral(name) + "," + textLiteral(schema) + ")", 2000)) {
                for (const auto &fk : fks->rows)
                    addEdge(collector, dep, {"table", schema, schema, fk.value(0).toString(), {}, {}}, true);
            }
            addParsedDefinition(collector, dep, sql, schema);
        }
    }
}

void collectMysql(Collector &collector) {
    const auto scope = collector.scopeDatabase.isEmpty() ? collector.profile.database
                                                         : collector.scopeDatabase;
    const auto schemaFilter = scope.isEmpty()
        ? QString("TABLE_SCHEMA NOT IN ('mysql','information_schema','performance_schema','sys')")
        : "TABLE_SCHEMA=" + textLiteral(scope);
    bool metadataViews = false, metadataRoutines = false;
    if (const auto views = tryQuery(collector,
            "SELECT TABLE_SCHEMA,TABLE_NAME,REFERENCED_TABLE_SCHEMA,REFERENCED_TABLE_NAME "
            "FROM information_schema.VIEW_TABLE_USAGE WHERE " + schemaFilter, 4000)) {
        metadataViews = true;
        for (const auto &row : views->rows) {
            CatalogDependencyObject dependent{"view", row.value(0).toString(),
                                             row.value(0).toString(), row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"table", row.value(2).toString(),
                                              row.value(2).toString(), row.value(3).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto usages = tryQuery(collector,
            "SELECT TABLE_SCHEMA,TABLE_NAME,ROUTINE_SCHEMA,ROUTINE_NAME "
            "FROM information_schema.VIEW_ROUTINE_USAGE WHERE " + schemaFilter, 4000)) {
        for (const auto &row : usages->rows) {
            CatalogDependencyObject dependent{"view", row.value(0).toString(),
                                             row.value(0).toString(), row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"procedure", row.value(2).toString(),
                                              row.value(2).toString(), row.value(3).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    const auto routineFilter = scope.isEmpty()
        ? QString("ROUTINE_SCHEMA NOT IN ('mysql','information_schema','performance_schema','sys')")
        : "ROUTINE_SCHEMA=" + textLiteral(scope);
    if (const auto uses = tryQuery(collector,
            "SELECT ROUTINE_SCHEMA,ROUTINE_NAME,ROUTINE_TYPE,TABLE_SCHEMA,TABLE_NAME "
            "FROM information_schema.ROUTINE_TABLE_USAGE WHERE " + routineFilter, 4000)) {
        metadataRoutines = true;
        for (const auto &row : uses->rows) {
            CatalogDependencyObject dependent{kindFromSqlType(row.value(2).toString()),
                                             row.value(0).toString(), row.value(0).toString(),
                                             row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"table", row.value(3).toString(),
                                              row.value(3).toString(), row.value(4).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto routines = tryQuery(collector,
            "SELECT ROUTINE_SCHEMA,ROUTINE_NAME,ROUTINE_TYPE,REFERENCED_ROUTINE_SCHEMA,"
            "REFERENCED_ROUTINE_NAME,REFERENCED_ROUTINE_TYPE "
            "FROM information_schema.ROUTINE_ROUTINE_USAGE WHERE " + routineFilter, 4000)) {
        metadataRoutines = true;
        for (const auto &row : routines->rows) {
            CatalogDependencyObject dependent{kindFromSqlType(row.value(2).toString()),
                                             row.value(0).toString(), row.value(0).toString(),
                                             row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{kindFromSqlType(row.value(5).toString()),
                                              row.value(3).toString(), row.value(3).toString(),
                                              row.value(4).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto triggers = tryQuery(collector,
            "SELECT TRIGGER_SCHEMA,TRIGGER_NAME,EVENT_OBJECT_SCHEMA,EVENT_OBJECT_TABLE,ACTION_STATEMENT "
            "FROM information_schema.TRIGGERS WHERE " +
            (scope.isEmpty() ? QString("TRIGGER_SCHEMA NOT IN ('mysql','information_schema','performance_schema','sys')")
                             : "TRIGGER_SCHEMA=" + textLiteral(scope)), 2000, maxDefinitionBytes)) {
        for (const auto &row : triggers->rows) {
            const auto schema = row.value(0).toString(), name = row.value(1).toString();
            const auto tableSchema = row.value(2).toString(), table = row.value(3).toString();
            CatalogDependencyObject dependent{"trigger", schema, schema, name, table, {}};
            CatalogDependencyObject referenced{"table", tableSchema, tableSchema, table, {}, {}};
            addEdge(collector, dependent, referenced, true);
            addParsedDefinition(collector, dependent, row.value(4).toString(), schema);
        }
    }
    if (const auto keys = tryQuery(collector,
            "SELECT TABLE_SCHEMA,TABLE_NAME,REFERENCED_TABLE_SCHEMA,REFERENCED_TABLE_NAME "
            "FROM information_schema.KEY_COLUMN_USAGE WHERE REFERENCED_TABLE_NAME IS NOT NULL AND " +
            schemaFilter, 4000)) {
        for (const auto &row : keys->rows) {
            CatalogDependencyObject dependent{"table", row.value(0).toString(), row.value(0).toString(),
                                             row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"table", row.value(2).toString(),
                                              row.value(2).toString(), row.value(3).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (!metadataViews || !metadataRoutines) {
        const auto views = tryQuery(collector,
            "SELECT TABLE_SCHEMA,TABLE_NAME,VIEW_DEFINITION FROM information_schema.VIEWS WHERE " +
            schemaFilter, 2000, maxDefinitionBytes);
        if (views) {
            for (const auto &row : views->rows) {
                const auto schema = row.value(0).toString();
                CatalogDependencyObject dependent{"view", schema, schema, row.value(1).toString(), {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
            }
        }
        if (!metadataRoutines) {
            const auto routines = tryQuery(collector,
                "SELECT ROUTINE_SCHEMA,ROUTINE_NAME,ROUTINE_TYPE,ROUTINE_DEFINITION "
                "FROM information_schema.ROUTINES WHERE " + routineFilter, 1000, maxDefinitionBytes);
            if (routines) {
                for (const auto &row : routines->rows) {
                    const auto schema = row.value(0).toString();
                    CatalogDependencyObject dependent{kindFromSqlType(row.value(2).toString()), schema,
                                                     schema, row.value(1).toString(), {}, {}};
                    registerKnown(collector, dependent);
                    addParsedDefinition(collector, dependent, row.value(3).toString(), schema);
                }
            }
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未查询到 MySQL 依赖目录，可能需要 SHOW VIEW 或查看例程定义的权限。");
}

void collectPostgres(Collector &collector) {
    bool metadata = false;
    const auto pgFilter = [&](const QString &col) { return dependencyPostgresSystemSchemaSql(collector.profile.driver, col); };
    if (const auto views = tryQuery(collector,
            "SELECT CASE WHEN v.relkind='m' THEN 'materialized view' ELSE 'view' END,"
            "n.nspname,v.relname,"
            "CASE WHEN rc.relkind='m' THEN 'materialized view' WHEN rc.relkind='v' THEN 'view' "
            "WHEN rc.relkind='S' THEN 'sequence' ELSE 'table' END,rn.nspname,rc.relname "
            "FROM pg_catalog.pg_rewrite rw "
            "JOIN pg_catalog.pg_class v ON v.oid=rw.ev_class "
            "JOIN pg_catalog.pg_namespace n ON n.oid=v.relnamespace "
            "JOIN pg_catalog.pg_depend d ON d.classid='pg_catalog.pg_rewrite'::pg_catalog.regclass "
            "AND d.objid=rw.oid AND d.refclassid='pg_catalog.pg_class'::pg_catalog.regclass "
            "JOIN pg_catalog.pg_class rc ON rc.oid=d.refobjid "
            "JOIN pg_catalog.pg_namespace rn ON rn.oid=rc.relnamespace "
            "WHERE v.relkind IN ('v','m') AND rc.relkind IN ('r','p','f','v','m','S') "
            "AND rc.oid<>v.oid AND " + pgFilter("n.nspname") + " AND " + pgFilter("rn.nspname"), 4000)) {
        metadata = true;
        for (const auto &row : views->rows) {
            CatalogDependencyObject dependent{kindFromSqlType(row.value(0).toString()), {}, row.value(1).toString(),
                                             row.value(2).toString(), {}, {}};
            CatalogDependencyObject referenced{kindFromSqlType(row.value(3).toString()), {}, row.value(4).toString(),
                                              row.value(5).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto keys = tryQuery(collector,
            "SELECT 'table',n.nspname,c.relname,'table',rn.nspname,rc.relname "
            "FROM pg_catalog.pg_constraint con "
            "JOIN pg_catalog.pg_class c ON c.oid=con.conrelid "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "JOIN pg_catalog.pg_class rc ON rc.oid=con.confrelid "
            "JOIN pg_catalog.pg_namespace rn ON rn.oid=rc.relnamespace "
            "WHERE con.contype='f' AND " + pgFilter("n.nspname") + " AND " + pgFilter("rn.nspname"), 4000)) {
        metadata = true;
        for (const auto &row : keys->rows)
            addRowEdge(collector, *keys, int(&row - keys->rows.constData()), 0, -1, 1, 2, 3, -1, 4, 5, true);
    }
    if (const auto triggers = tryQuery(collector,
            "SELECT tn.nspname,t.tgname,tc.relname,pn.nspname,p.proname "
            "FROM pg_catalog.pg_trigger t "
            "JOIN pg_catalog.pg_class tc ON tc.oid=t.tgrelid "
            "JOIN pg_catalog.pg_namespace tn ON tn.oid=tc.relnamespace "
            "JOIN pg_catalog.pg_proc p ON p.oid=t.tgfoid "
            "JOIN pg_catalog.pg_namespace pn ON pn.oid=p.pronamespace "
            "WHERE NOT t.tgisinternal AND " + pgFilter("tn.nspname"), 4000)) {
        metadata = true;
        for (const auto &row : triggers->rows) {
            const auto schema = row.value(0).toString(), name = row.value(1).toString();
            const auto table = row.value(2).toString();
            CatalogDependencyObject dependent{"trigger", {}, schema, name, table, {}};
            CatalogDependencyObject tableRef{"table", {}, schema, table, {}, {}};
            addEdge(collector, dependent, tableRef, true);
            CatalogDependencyObject functionRef{"function", {}, row.value(3).toString(),
                                               row.value(4).toString(), {}, {}};
            addEdge(collector, dependent, functionRef, true);
        }
    }
    if (const auto sequences = tryQuery(collector,
            "SELECT 'table',tn.nspname,tc.relname,'sequence',sn.nspname,sc.relname "
            "FROM pg_catalog.pg_depend d "
            "JOIN pg_catalog.pg_class tc ON tc.oid=d.objid AND "
            "d.classid='pg_catalog.pg_class'::pg_catalog.regclass "
            "JOIN pg_catalog.pg_namespace tn ON tn.oid=tc.relnamespace "
            "JOIN pg_catalog.pg_class sc ON sc.oid=d.refobjid AND "
            "d.refclassid='pg_catalog.pg_class'::pg_catalog.regclass "
            "JOIN pg_catalog.pg_namespace sn ON sn.oid=sc.relnamespace "
            "WHERE sc.relkind='S' AND d.refobjsubid>0 AND tc.relkind IN ('r','p','f') AND " +
            pgFilter("tn.nspname"), 4000)) {
        metadata = true;
        for (const auto &row : sequences->rows) {
            CatalogDependencyObject dependent{"table", {}, row.value(1).toString(), row.value(2).toString(), {}, {}};
            CatalogDependencyObject referenced{"sequence", {}, row.value(4).toString(), row.value(5).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    // SQL and PL/pgSQL routine bodies can reference relations that pg_depend
    // does not track. Read their definitions and parse the statements.
    auto functions = tryQuery(collector,
        "SELECT n.nspname,p.proname,CASE WHEN p.prokind='p' THEN 'procedure' ELSE 'function' END,"
        "pg_catalog.pg_get_functiondef(p.oid) "
        "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
        "JOIN pg_catalog.pg_language l ON l.oid=p.prolang "
        "WHERE p.prokind IN ('f','p') AND l.lanname IN ('sql','plpgsql') AND " +
        pgFilter("n.nspname") + " ORDER BY n.nspname,p.proname LIMIT 600", 600, maxDefinitionBytes);
    if (!functions) {
        functions = tryQuery(collector,
            "SELECT n.nspname,p.proname,'function',pg_catalog.pg_get_functiondef(p.oid) "
            "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
            "WHERE " + pgFilter("n.nspname") + " ORDER BY n.nspname,p.proname LIMIT 600",
            600, maxDefinitionBytes);
    }
    if (functions) {
        for (const auto &row : functions->rows) {
            if (collector.cancel->load()) throw Cancelled();
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{kindFromSqlType(row.value(2).toString()), {}, schema,
                                             row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(3).toString(), schema);
        }
    }
    if (!metadata) {
        if (const auto views = tryQuery(collector,
                "SELECT table_schema,table_name,view_definition FROM information_schema.views WHERE " +
                pgFilter("table_schema"), 2000, maxDefinitionBytes)) {
            metadata = true;
            for (const auto &row : views->rows) {
                const auto schema = row.value(0).toString();
                CatalogDependencyObject dependent{"view", {}, schema, row.value(1).toString(), {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
            }
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未查询到 PostgreSQL 依赖目录；对象定义可能不可见。");
}

void collectSqlServer(Collector &collector) {
    bool metadata = false;
    if (const auto expressions = tryQuery(collector,
            "SELECT CASE o.type WHEN 'V' THEN 'view' WHEN 'P' THEN 'procedure' "
            "WHEN 'FN' THEN 'function' WHEN 'IF' THEN 'function' WHEN 'TF' THEN 'function' "
            "WHEN 'TR' THEN 'trigger' WHEN 'SN' THEN 'synonym' ELSE 'table' END,"
            "s.name,o.name,"
            "CASE WHEN ro.type='V' THEN 'view' WHEN ro.type='P' THEN 'procedure' "
            "WHEN ro.type IN ('FN','IF','TF') THEN 'function' WHEN ro.type='SN' THEN 'synonym' "
            "ELSE 'table' END,"
            "COALESCE(rs.name,d.referenced_schema_name,'dbo'),"
            "COALESCE(ro.name,d.referenced_entity_name),d.referenced_database_name "
            "FROM sys.sql_expression_dependencies d "
            "JOIN sys.objects o ON o.object_id=d.referencing_id "
            "JOIN sys.schemas s ON s.schema_id=o.schema_id "
            "LEFT JOIN sys.objects ro ON ro.object_id=d.referenced_id "
            "LEFT JOIN sys.schemas rs ON rs.schema_id=ro.schema_id "
            "WHERE o.is_ms_shipped=0 AND d.referenced_minor_id=0 "
            "AND d.referenced_entity_name IS NOT NULL AND s.name<>'sys'", 4000)) {
        metadata = true;
        for (const auto &row : expressions->rows) {
            CatalogDependencyObject dependent{kindFromSqlType(row.value(0).toString()), {},
                                             row.value(1).toString(), row.value(2).toString(), {}, {}};
            CatalogDependencyObject referenced{kindFromSqlType(row.value(3).toString()),
                                              row.value(6).toString(), row.value(4).toString(),
                                              row.value(5).toString(), {}, {}};
            if (!row.value(6).toString().isEmpty())
                referenced.detail = "跨数据库引用";
            addEdge(collector, dependent, referenced, true, referenced.detail);
        }
    }
    if (const auto keys = tryQuery(collector,
            "SELECT 'table',ps.name,pt.name,'table',rs.name,rt.name "
            "FROM sys.foreign_keys fk "
            "JOIN sys.tables pt ON pt.object_id=fk.parent_object_id "
            "JOIN sys.schemas ps ON ps.schema_id=pt.schema_id "
            "JOIN sys.tables rt ON rt.object_id=fk.referenced_object_id "
            "JOIN sys.schemas rs ON rs.schema_id=rt.schema_id", 4000)) {
        metadata = true;
        for (const auto &row : keys->rows)
            addRowEdge(collector, *keys, int(&row - keys->rows.constData()), 0, -1, 1, 2, 3, -1, 4, 5, true);
    }
    if (const auto triggers = tryQuery(collector,
            "SELECT ts.name,tr.name,t.name FROM sys.triggers tr "
            "JOIN sys.tables t ON t.object_id=tr.parent_id "
            "JOIN sys.schemas ts ON ts.schema_id=t.schema_id "
            "WHERE tr.is_ms_shipped=0", 4000)) {
        metadata = true;
        for (const auto &row : triggers->rows)
            addTriggerTable(collector, row.value(0).toString(), row.value(1).toString(),
                            row.value(0).toString(), row.value(2).toString());
    }
    if (!metadata) {
        if (const auto modules = tryQuery(collector,
                "SELECT s.name,o.name,CASE o.type WHEN 'V' THEN 'view' WHEN 'P' THEN 'procedure' "
                "WHEN 'FN' THEN 'function' WHEN 'IF' THEN 'function' WHEN 'TF' THEN 'function' "
                "WHEN 'TR' THEN 'trigger' ELSE 'table' END,m.definition "
                "FROM sys.sql_modules m JOIN sys.objects o ON o.object_id=m.object_id "
                "JOIN sys.schemas s ON s.schema_id=o.schema_id "
                "WHERE o.is_ms_shipped=0 ORDER BY s.name,o.name LIMIT 600", 600, maxDefinitionBytes)) {
            for (const auto &row : modules->rows) {
                const auto schema = row.value(0).toString();
                CatalogDependencyObject dependent{kindFromSqlType(row.value(2).toString()), {}, schema,
                                                 row.value(1).toString(), {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, row.value(3).toString(), schema);
            }
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未查询到 SQL Server 依赖目录；当前账号可能需要 VIEW DEFINITION 权限。");
}

void collectOracle(Collector &collector) {
    bool metadata = false;
    const auto ownerFilter = [&](const QString &col) { return dependencyOracleSystemOwnerSql(collector.profile.driver, col); };
    const auto systemOwners = ownerFilter("OWNER");
    if (const auto dependencies = tryQuery(collector,
            "SELECT OWNER,NAME,TYPE,REFERENCED_OWNER,REFERENCED_NAME,REFERENCED_TYPE FROM ALL_DEPENDENCIES WHERE " + systemOwners + " AND " + ownerFilter("REFERENCED_OWNER") +
            " AND TYPE IN ('VIEW','TABLE','PROCEDURE','FUNCTION','PACKAGE','PACKAGE BODY','TRIGGER','MATERIALIZED VIEW','SYNONYM') AND REFERENCED_TYPE IN ('TABLE','VIEW','PROCEDURE','FUNCTION','PACKAGE','TRIGGER','MATERIALIZED VIEW','SEQUENCE','SYNONYM')", 4000)) {
        metadata = true;
        for (const auto &row : dependencies->rows) {
            CatalogDependencyObject dependent{kindFromSqlType(row.value(2).toString()), {},
                                             row.value(0).toString(), row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{kindFromSqlType(row.value(5).toString()), {},
                                              row.value(3).toString(), row.value(4).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto keys = tryQuery(collector,
            "SELECT c.OWNER,c.TABLE_NAME,rc.OWNER,rc.TABLE_NAME FROM ALL_CONSTRAINTS c "
            "JOIN ALL_CONSTRAINTS rc ON rc.OWNER=c.R_OWNER AND rc.CONSTRAINT_NAME=c.R_CONSTRAINT_NAME "
            "WHERE c.CONSTRAINT_TYPE='R' AND " + ownerFilter("c.OWNER") + " AND " +
            ownerFilter("rc.OWNER"), 4000)) {
        metadata = true;
        for (const auto &row : keys->rows) {
            CatalogDependencyObject dependent{"table", {}, row.value(0).toString(), row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"table", {}, row.value(2).toString(), row.value(3).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto triggers = tryQuery(collector,
            "SELECT OWNER,TRIGGER_NAME,TABLE_OWNER,TABLE_NAME FROM ALL_TRIGGERS WHERE " +
            systemOwners, 4000)) {
        metadata = true;
        for (const auto &row : triggers->rows)
            addTriggerTable(collector, row.value(0).toString(), row.value(1).toString(),
                            row.value(2).toString(), row.value(3).toString());
    }
    if (!metadata) {
        if (const auto views = tryQuery(collector,
                "SELECT OWNER,VIEW_NAME,TEXT FROM ALL_VIEWS WHERE " + systemOwners,
                2000, maxDefinitionBytes)) {
            for (const auto &row : views->rows) {
                const auto schema = row.value(0).toString();
                CatalogDependencyObject dependent{"view", {}, schema, row.value(1).toString(), {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
            }
        }
        if (const auto sources = tryQuery(collector,
                "SELECT OWNER,NAME,TYPE,TEXT FROM ALL_SOURCE WHERE " + systemOwners +
                " AND TYPE IN ('PROCEDURE','FUNCTION','TRIGGER','PACKAGE','PACKAGE BODY') "
                "ORDER BY OWNER,NAME,TYPE,LINE", 20000, maxDefinitionBytes)) {
            QString currentKey, currentText;
            auto flush = [&] {
                if (currentText.isEmpty()) return;
                const auto parts = currentKey.split(QChar(0x1f));
                if (parts.size() != 3) return;
                CatalogDependencyObject dependent{kindFromSqlType(parts[2]), {}, parts[0], parts[1], {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, currentText, parts[0]);
                currentText.clear();
            };
            for (const auto &row : sources->rows) {
                const auto key = row.value(0).toString() + QChar(0x1f) + row.value(1).toString() +
                    QChar(0x1f) + row.value(2).toString();
                if (!currentKey.isEmpty() && key != currentKey) flush();
                currentKey = key;
                currentText += row.value(3).toString() + '\n';
            }
            flush();
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未查询到 Oracle 依赖目录；当前账号可能需要访问 ALL_DEPENDENCIES 的权限。");
}

void collectDb2(Collector &collector) {
    bool metadata = false;
    if (const auto views = tryQuery(collector,
            "SELECT VIEWSCHEMA,VIEWNAME,BSCHEMA,BNAME,BTYPE FROM SYSCAT.VIEWDEP "
            "WHERE VIEWSCHEMA NOT LIKE 'SYS%'", 4000)) {
        metadata = true;
        for (const auto &row : views->rows) {
            const auto type = row.value(4).toString().trimmed().toUpper();
            CatalogDependencyObject dependent{"view", {}, row.value(0).toString(), row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{type == "V" ? "view" : "table", {},
                                              row.value(2).toString(), row.value(3).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto dependencies = tryQuery(collector,
            "SELECT BSCHEMA,BNAME,BTYPE,DSCHEMA,DNAME,DTYPE FROM SYSCAT.DEPENDENCIES "
            "WHERE BSCHEMA NOT LIKE 'SYS%' AND DSCHEMA NOT LIKE 'SYS%'", 4000)) {
        metadata = true;
        for (const auto &row : dependencies->rows) {
            const auto dependentType = row.value(2).toString().trimmed().toUpper();
            const auto referencedType = row.value(5).toString().trimmed().toUpper();
            CatalogDependencyObject dependent;
            dependent.kind = dependentType == "F" ? "function" : dependentType == "P" ? "procedure" :
                dependentType == "T" ? "trigger" : "view";
            dependent.schema = row.value(0).toString();
            dependent.object = row.value(1).toString();
            CatalogDependencyObject referenced;
            referenced.kind = referencedType == "V" ? "view" : referencedType == "S" ? "table" :
                referencedType == "F" ? "function" : referencedType == "P" ? "procedure" : "table";
            referenced.schema = row.value(3).toString();
            referenced.object = row.value(4).toString();
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto keys = tryQuery(collector, "SELECT TABSCHEMA,TABNAME,REFTABSCHEMA,REFTABNAME FROM SYSCAT.REFERENCES WHERE TABSCHEMA NOT LIKE 'SYS%' AND REFTABSCHEMA NOT LIKE 'SYS%'", 4000)) {
        metadata = true;
        for (const auto &row : keys->rows) {
            CatalogDependencyObject dependent{"table", {}, row.value(0).toString(), row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"table", {}, row.value(2).toString(), row.value(3).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto triggers = tryQuery(collector, "SELECT TRIGSCHEMA,TRIGNAME,TABSCHEMA,TABNAME FROM SYSCAT.TRIGGERS WHERE TRIGSCHEMA NOT LIKE 'SYS%'", 4000)) {
        metadata = true;
        for (const auto &row : triggers->rows)
            addTriggerTable(collector, row.value(0).toString(), row.value(1).toString(),
                            row.value(2).toString(), row.value(3).toString());
    }
    if (!metadata) {
        if (const auto views = tryQuery(collector,
                "SELECT VIEWSCHEMA,VIEWNAME,TEXT FROM SYSCAT.VIEWS WHERE VIEWSCHEMA NOT LIKE 'SYS%'",
                2000, maxDefinitionBytes)) {
            for (const auto &row : views->rows) {
                const auto schema = row.value(0).toString();
                CatalogDependencyObject dependent{"view", {}, schema, row.value(1).toString(), {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
            }
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未查询到 Db2 依赖目录；当前账号可能需要 SYSCAT 目录读取权限。");
}

void collectFirebird(Collector &collector) {
    bool metadata = false;
    if (const auto views = tryQuery(collector, "SELECT v.RDB$VIEW_NAME,r.RDB$RELATION_NAME FROM RDB$VIEW_RELATIONS v JOIN RDB$RELATIONS r ON r.RDB$RELATION_NAME=v.RDB$RELATION_NAME WHERE COALESCE(r.RDB$SYSTEM_FLAG,0)=0", 4000)) {
        metadata = true;
        for (const auto &row : views->rows) {
            CatalogDependencyObject dependent{"view", {}, {}, row.value(0).toString().trimmed(), {}, {}};
            CatalogDependencyObject referenced{"table", {}, {}, row.value(1).toString().trimmed(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto dependencies = tryQuery(collector,
            "SELECT RDB$DEPENDENT_NAME,RDB$DEPENDENT_TYPE,RDB$DEPENDED_ON_NAME,RDB$DEPENDED_ON_TYPE FROM RDB$DEPENDENCIES WHERE RDB$DEPENDENT_TYPE IN (0,1,2,5,11) AND RDB$DEPENDED_ON_TYPE IN (0,1,5,11) AND RDB$DEPENDENT_NAME NOT LIKE 'RDB$%' AND RDB$DEPENDENT_NAME NOT LIKE 'MON$%' AND RDB$DEPENDENT_NAME NOT LIKE 'SEC$%' AND RDB$DEPENDED_ON_NAME NOT LIKE 'RDB$%' AND RDB$DEPENDED_ON_NAME NOT LIKE 'MON$%' AND RDB$DEPENDED_ON_NAME NOT LIKE 'SEC$%'", 4000)) {
        metadata = true;
        const auto kind = [](int type) {
            switch (type) {
            case 0: return QString("table");
            case 1: return QString("view");
            case 2: return QString("trigger");
            case 5: return QString("procedure");
            case 11: return QString("sequence");
            default: return QString("object");
            }
        };
        for (const auto &row : dependencies->rows) {
            CatalogDependencyObject dependent{kind(row.value(1).toInt()), {}, {},
                                             row.value(0).toString().trimmed(), {}, {}};
            CatalogDependencyObject referenced{kind(row.value(3).toInt()), {}, {},
                                              row.value(2).toString().trimmed(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (const auto keys = tryQuery(collector, "SELECT f.RDB$RELATION_NAME,p.RDB$RELATION_NAME FROM RDB$RELATION_CONSTRAINTS f JOIN RDB$REF_CONSTRAINTS r ON r.RDB$CONSTRAINT_NAME=f.RDB$CONSTRAINT_NAME JOIN RDB$RELATION_CONSTRAINTS p ON p.RDB$CONSTRAINT_NAME=r.RDB$CONST_NAME_UQ WHERE f.RDB$CONSTRAINT_TYPE='FOREIGN KEY' AND f.RDB$RELATION_NAME NOT LIKE 'RDB$%' AND p.RDB$RELATION_NAME NOT LIKE 'RDB$%'", 4000)) {
        metadata = true;
        for (const auto &row : keys->rows) {
            CatalogDependencyObject dependent{"table", {}, {}, row.value(0).toString().trimmed(), {}, {}};
            CatalogDependencyObject referenced{"table", {}, {}, row.value(1).toString().trimmed(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (!metadata) {
        if (const auto views = tryQuery(collector,
                "SELECT RDB$VIEW_NAME,RDB$VIEW_SOURCE FROM RDB$RELATIONS "
                "WHERE RDB$VIEW_BLR IS NOT NULL", 2000, maxDefinitionBytes)) {
            for (const auto &row : views->rows) {
                CatalogDependencyObject dependent{"view", {}, {}, row.value(0).toString().trimmed(), {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, row.value(1).toString(), {});
            }
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未查询到 Firebird 依赖目录。");
}

void collectDerby(Collector &collector) {
    bool any = false;
    if (const auto views = tryQuery(collector,
            "SELECT s.SCHEMANAME,t.TABLENAME,v.VIEWDEFINITION FROM SYS.SYSVIEWS v "
            "JOIN SYS.SYSTABLES t ON t.TABLEID=v.TABLEID "
            "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID "
            "WHERE s.SCHEMANAME NOT LIKE 'SYS%' AND s.SCHEMANAME NOT IN ('SQLJ','NULLID','SESSION')", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", {}, schema, row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (const auto triggers = tryQuery(collector,
            "SELECT s.SCHEMANAME,tr.TRIGGERNAME,t.TABLENAME,tr.TRIGGERDEFINITION "
            "FROM SYS.SYSTRIGGERS tr JOIN SYS.SYSTABLES t ON t.TABLEID=tr.EVENTOBJECTID "
            "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID "
            "WHERE s.SCHEMANAME NOT LIKE 'SYS%' AND s.SCHEMANAME NOT IN ('SQLJ','NULLID','SESSION')", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : triggers->rows) {
            const auto schema = row.value(0).toString();
            addTriggerTable(collector, schema, row.value(1).toString(), schema, row.value(2).toString());
            CatalogDependencyObject dependent{"trigger", {}, schema, row.value(1).toString(),
                                             row.value(2).toString(), {}};
            addParsedDefinition(collector, dependent, row.value(3).toString(), schema);
        }
    }
    if (!any) collector.warn("未能读取 Derby 系统视图或触发器定义。");
}

void collectH2Family(Collector &collector) {
    parseInformationSchemaDefinitions(collector);
}

void collectDuckDb(Collector &collector) {
    if (const auto views = tryQuery(collector,
            "SELECT database_name,schema_name,view_name,sql FROM duckdb_views() "
            "WHERE NOT internal", 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto database = row.value(0).toString(), schema = row.value(1).toString();
            CatalogDependencyObject dependent{"view", schema, schema, row.value(2).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(3).toString(), schema);
        }
    }
    if (const auto tables = tryQuery(collector,
            "SELECT database_name,schema_name,table_name FROM duckdb_tables() WHERE NOT internal", 4000)) {
        for (const auto &row : tables->rows) {
            const auto schema = row.value(1).toString();
            registerKnown(collector, {"table", schema, schema, row.value(2).toString(), {}, {}});
        }
    }
    if (const auto keys = tryQuery(collector,
            "SELECT schema_name,table_name,constraint_text FROM duckdb_constraints() "
            "WHERE constraint_type='FOREIGN KEY'", 4000)) {
        static const QRegularExpression references(
            R"REGEX(REFERENCES\s+((?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$]*)(?:\s*\.\s*(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$]*))*))REGEX",
            QRegularExpression::CaseInsensitiveOption);
        for (const auto &row : keys->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"table", schema, schema, row.value(1).toString(), {}, {}};
            const auto match = references.match(row.value(2).toString());
            if (!match.hasMatch()) continue;
            auto target = match.captured(1);
            target.remove('"');
            target.remove('`');
            target.remove('[');
            target.remove(']');
            const auto parts = target.split('.', Qt::SkipEmptyParts);
            CatalogDependencyObject referenced{"table", {}, schema, parts.back().trimmed(), {}, {}};
            if (parts.size() >= 2) referenced.schema = parts.at(parts.size() - 2).trimmed();
            addEdge(collector, dependent, referenced, true);
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未从 DuckDB 对象定义中解析到依赖关系。");
}

void collectClickHouse(Collector &collector) {
    auto tables = tryQuery(collector,
        "SELECT database,name,engine,dependencies_database,dependencies_table,create_table_query "
        "FROM system.tables WHERE database NOT IN ('system','information_schema','INFORMATION_SCHEMA') "
        "AND is_temporary=0", 2000, maxDefinitionBytes);
    bool hasDependencies = true;
    if (!tables) {
        hasDependencies = false;
        tables = tryQuery(collector,
            "SELECT database,name,engine,create_table_query FROM system.tables "
            "WHERE database NOT IN ('system','information_schema','INFORMATION_SCHEMA') "
            "AND is_temporary=0", 2000, maxDefinitionBytes);
    }
    if (!tables) {
        collector.warn("未能读取 ClickHouse 系统表。");
        return;
    }
    for (const auto &row : tables->rows) {
        const auto database = row.value(0).toString(), name = row.value(1).toString();
        const auto engine = row.value(2).toString();
        const auto sql = row.value(hasDependencies ? 5 : 3).toString();
        const QString kind = engine == "View" ? "view" : engine == "MaterializedView" ? "materializedView" : "table";
        CatalogDependencyObject dependent{kind, database, database, name, {}, {}};
        registerKnown(collector, dependent);
        if (hasDependencies) {
            const auto databases = variantStrings(row.value(3));
            const auto names = variantStrings(row.value(4));
            for (int i = 0; i < names.size(); ++i) {
                CatalogDependencyObject referenced{"table", i < databases.size() ? databases.at(i) : database,
                                                  i < databases.size() ? databases.at(i) : database,
                                                  names.at(i), {}, {}};
                addEdge(collector, dependent, referenced, true);
            }
        }
        if (kind != "table") addParsedDefinition(collector, dependent, sql, database);
    }
    if (collector.edges.isEmpty())
        collector.warn("未从 ClickHouse 表定义中解析到依赖关系。");
}

void collectSnowflake(Collector &collector) {
    if (const auto usage = tryQuery(collector,
            "SELECT REFERENCING_OBJECT_DOMAIN,REFERENCING_OBJECT_DATABASE,"
            "REFERENCING_OBJECT_SCHEMA,REFERENCING_OBJECT_NAME,REFERENCED_OBJECT_DOMAIN,"
            "REFERENCED_OBJECT_DATABASE,REFERENCED_OBJECT_SCHEMA,REFERENCED_OBJECT_NAME "
            "FROM SNOWFLAKE.ACCOUNT_USAGE.OBJECT_DEPENDENCIES WHERE DELETED IS NULL", 4000)) {
        collector.warn("Snowflake 依赖图来自 ACCOUNT_USAGE，可能有延迟。");
        for (const auto &row : usage->rows) {
            CatalogDependencyObject dependent{kindFromSqlType(row.value(0).toString()),
                                             row.value(1).toString(), row.value(2).toString(),
                                             row.value(3).toString(), {}, {}};
            CatalogDependencyObject referenced{kindFromSqlType(row.value(4).toString()),
                                              row.value(5).toString(), row.value(6).toString(),
                                              row.value(7).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
        return;
    }
    const auto database = collector.scopeDatabase.isEmpty() ? collector.profile.database
                                                            : collector.scopeDatabase;
    const auto table = database.isEmpty() ? QString("INFORMATION_SCHEMA.VIEWS")
                                          : identifier(database, K::Snowflake) + ".INFORMATION_SCHEMA.VIEWS";
    if (const auto views = tryQuery(collector,
            "SELECT TABLE_SCHEMA,TABLE_NAME,VIEW_DEFINITION FROM " + table, 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", database, schema, row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("无法访问 Snowflake 依赖目录；需要 ACCOUNT_USAGE 或视图定义权限。");
}

void collectBigQuery(Collector &collector) {
    const auto database = collector.scopeDatabase.isEmpty() ? collector.profile.database
                                                            : collector.scopeDatabase;
    const auto dataset = collector.scopeSchema;
    QString table;
    if (!database.isEmpty() && !dataset.isEmpty())
        table = "`" + database + "." + dataset + ".INFORMATION_SCHEMA.VIEWS`";
    else if (!collector.profile.bigQueryLocation.isEmpty())
        table = "`region-" + collector.profile.bigQueryLocation.toLower() + ".INFORMATION_SCHEMA.VIEWS`";
    else
        table = "`region-us`.INFORMATION_SCHEMA.VIEWS";
    if (const auto views = tryQuery(collector,
            "SELECT table_schema,table_name,view_definition FROM " + table, 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", database, schema, row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未读取到 BigQuery 视图定义；请确认数据集和区域。");
}

void collectDatabend(Collector &collector) {
    bool any = false;
    if (const auto tables = tryQuery(collector, "SELECT database,name,engine,create_table_query FROM system.tables WHERE database NOT IN ('system','information_schema','INFORMATION_SCHEMA')", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : tables->rows) {
            const auto database = row.value(0).toString();
            const auto engine = row.value(2).toString().toUpper();
            const auto kind = engine.contains("MATERIALIZED") ? "materializedView" :
                engine.contains("VIEW") ? "view" : "table";
            CatalogDependencyObject dependent{kind, database, database, row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            if (kind != "table") addParsedDefinition(collector, dependent, row.value(3).toString(), database);
        }
    }
    if (!any) parseInformationSchemaDefinitions(collector);
    if (collector.edges.isEmpty()) collector.warn("未从 Databend 表定义中解析到依赖关系。");
}

void collectTrinoFamily(Collector &collector) {
    if (const auto views = tryQuery(collector, "SELECT table_schema,table_name,view_definition FROM information_schema.views WHERE table_schema NOT IN ('information_schema','system','sys')", 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", collector.scopeDatabase, schema,
                                             row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未读取到视图定义；当前目录或账号可能没有 information_schema.views 权限。");
}

void collectHiveFamily(Collector &collector) {
    bool any = false;
    if (const auto views = tryQuery(collector, "SELECT table_schema,table_name,view_definition FROM information_schema.views WHERE table_schema NOT IN ('information_schema','system','sys')", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", collector.scopeDatabase, schema,
                                             row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (!any) {
        // Older Hive and Impala expose views only through SHOW CREATE TABLE.
        if (const auto tables = tryQuery(collector, "SHOW TABLES", 250)) {
            for (const auto &row : tables->rows) {
                const auto name = row.value(0).toString();
                if (name.isEmpty()) continue;
                if (collector.cancel->load()) throw Cancelled();
                const auto definition = tryQuery(collector,
                    "SHOW CREATE TABLE " + identifier(name, collector.profile.driver), 1,
                    maxDefinitionBytes);
                if (!definition || definition->rows.isEmpty()) continue;
                const auto sql = definition->rows.front().value(0).toString();
                if (!sql.contains("VIEW", Qt::CaseInsensitive)) continue;
                const auto schema = collector.scopeSchema;
                CatalogDependencyObject dependent{"view", collector.scopeDatabase, schema, name, {}, {}};
                registerKnown(collector, dependent);
                addParsedDefinition(collector, dependent, sql, schema);
            }
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未读取到视图定义；仅能解析当前数据库可见的视图。");
}

void collectTeradata(Collector &collector) {
    if (const auto views = tryQuery(collector,
            "SELECT DatabaseName,TableName,RequestText FROM DBC.TablesV "
            "WHERE TableKind='V' AND RequestText IS NOT NULL", 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", schema, schema, row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    } else {
        collector.warn("未能读取 Teradata DBC.TablesV 中的视图定义。");
    }
}

void collectVertica(Collector &collector) {
    if (const auto views = tryQuery(collector, "SELECT table_schema,table_name,view_definition FROM v_catalog.views WHERE table_schema NOT IN ('v_catalog','v_monitor','v_internal','information_schema')", 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", collector.scopeDatabase, schema,
                                             row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未读取到 Vertica 视图定义。");
}

void collectExasol(Collector &collector) {
    if (const auto views = tryQuery(collector, "SELECT VIEW_SCHEMA,VIEW_NAME,VIEW_TEXT FROM EXA_ALL_VIEWS WHERE VIEW_SCHEMA NOT IN ('SYS','EXA_STATISTICS','INFORMATION_SCHEMA')", 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", collector.scopeDatabase, schema,
                                             row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未读取到 Exasol 视图定义。");
}

void collectHana(Collector &collector) {
    if (const auto dependencies = tryQuery(collector,
            "SELECT BASE_SCHEMA_NAME,BASE_OBJECT_NAME,BASE_OBJECT_TYPE,"
            "DEPENDENT_SCHEMA_NAME,DEPENDENT_OBJECT_NAME,DEPENDENT_OBJECT_TYPE "
            "FROM SYS.OBJECT_DEPENDENCIES WHERE BASE_SCHEMA_NAME NOT IN ('SYS','SYSTEM','INFORMATION_SCHEMA') "
            "AND BASE_SCHEMA_NAME NOT LIKE '_SYS_%' AND DEPENDENT_SCHEMA_NAME NOT IN ('SYS','SYSTEM','INFORMATION_SCHEMA') "
            "AND DEPENDENT_SCHEMA_NAME NOT LIKE '_SYS_%'", 4000)) {
        for (const auto &row : dependencies->rows) {
            CatalogDependencyObject dependent{kindFromSqlType(row.value(5).toString()), {},
                                             row.value(3).toString(), row.value(4).toString(), {}, {}};
            CatalogDependencyObject referenced{kindFromSqlType(row.value(2).toString()), {},
                                              row.value(0).toString(), row.value(1).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
        return;
    }
    if (const auto views = tryQuery(collector, "SELECT SCHEMA_NAME,VIEW_NAME,DEFINITION FROM SYS.VIEWS WHERE SCHEMA_NAME NOT IN ('SYS','SYSTEM','INFORMATION_SCHEMA') AND SCHEMA_NAME NOT LIKE '_SYS_%'", 2000, maxDefinitionBytes)) {
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", collector.scopeDatabase, schema,
                                             row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (collector.edges.isEmpty())
        collector.warn("未读取到 SAP HANA 依赖目录或视图定义。");
}

void collectInformix(Collector &collector) {
    bool any = false;
    if (const auto views = tryQuery(collector,
            "SELECT owner,viewname,viewtext FROM sysviews", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : views->rows) {
            const auto schema = row.value(0).toString();
            CatalogDependencyObject dependent{"view", {}, schema, row.value(1).toString(), {}, {}};
            registerKnown(collector, dependent);
            addParsedDefinition(collector, dependent, row.value(2).toString(), schema);
        }
    }
    if (const auto triggers = tryQuery(collector,
            "SELECT t.owner,tr.trigname,t.tabname,tr.data FROM systriggers tr "
            "JOIN systables t ON t.tabid=tr.tabid", 2000, maxDefinitionBytes)) {
        any = true;
        for (const auto &row : triggers->rows) {
            const auto schema = row.value(0).toString();
            addTriggerTable(collector, schema, row.value(1).toString(), schema, row.value(2).toString());
            CatalogDependencyObject dependent{"trigger", {}, schema, row.value(1).toString(),
                                             row.value(2).toString(), {}};
            addParsedDefinition(collector, dependent, row.value(3).toString(), schema);
        }
    }
    if (!any) collector.warn("未读取到 Informix 视图或触发器定义。");
}

void collectCql(Collector &collector) {
    if (const auto views = tryQuery(collector, "SELECT keyspace_name,view_name,base_table_name FROM system_schema.views WHERE keyspace_name NOT IN ('system','system_schema','system_auth','system_distributed','system_traces','system_views','system_virtual_schema')", 4000)) {
        for (const auto &row : views->rows) {
            const auto keyspace = row.value(0).toString();
            CatalogDependencyObject dependent{"view", keyspace, keyspace, row.value(1).toString(), {}, {}};
            CatalogDependencyObject referenced{"table", keyspace, keyspace, row.value(2).toString(), {}, {}};
            addEdge(collector, dependent, referenced, true);
        }
    } else {
        collector.warn("未读取到 Cassandra 物化视图目录。");
    }
}

void collectGenericInformationSchema(Collector &collector) {
    parseInformationSchemaDefinitions(collector);
}

void collectByDriver(Collector &collector) {
    const auto driver = collector.profile.driver;
    using K = DatabaseKind;
    if (driver == K::SQLite || usesRemoteSqliteDialect(driver)) {
        collectSqlite(collector);
    } else if (isMySqlFamily(driver) || isAnalyticalMySql(driver) || driver == K::Dolt ||
               driver == K::SelectDb || driver == K::SingleStore || driver == K::CustomMySql ||
               driver == K::GBase8a) {
        collectMysql(collector);
    } else if (usesPostgresCatalogDdl(driver) || usesGaussCatalog(driver) ||
               isDistributedPostgres(driver) || driver == K::Doltgres || driver == K::Kingbase ||
               driver == K::UxDb || driver == K::KwDb || driver == K::Redshift ||
               driver == K::Hologres || isStreamingSql(driver)) {
        collectPostgres(collector);
    } else if (driver == K::SQLServer) {
        collectSqlServer(collector);
    } else if (usesOracleSql(driver) || driver == K::Dameng || driver == K::YashanDb ||
               driver == K::Oscar || driver == K::XuguDb || driver == K::SunDb) {
        collectOracle(collector);
    } else if (driver == K::Db2) {
        collectDb2(collector);
    } else if (driver == K::Firebird) {
        collectFirebird(collector);
    } else if (driver == K::Derby) {
        collectDerby(collector);
    } else if (isH2Family(driver) || driver == K::HsqlDb) {
        collectH2Family(collector);
    } else if (driver == K::DuckDb) {
        collectDuckDb(collector);
    } else if (driver == K::ClickHouse) {
        collectClickHouse(collector);
    } else if (driver == K::Snowflake) {
        collectSnowflake(collector);
    } else if (driver == K::BigQuery) {
        collectBigQuery(collector);
    } else if (driver == K::Databend) {
        collectDatabend(collector);
    } else if (isTrinoFamily(driver) || driver == K::Dremio || driver == K::Kylin) {
        collectTrinoFamily(collector);
    } else if (driver == K::Hive || usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver) ||
               driver == K::DatabricksSql || driver == K::Impala) {
        collectHiveFamily(collector);
    } else if (driver == K::Teradata) {
        collectTeradata(collector);
    } else if (driver == K::Vertica) {
        collectVertica(collector);
    } else if (driver == K::Exasol) {
        collectExasol(collector);
    } else if (driver == K::SapHana) {
        collectHana(collector);
    } else if (driver == K::Informix || driver == K::GBase8s) {
        collectInformix(collector);
    } else if (isCqlFamily(driver)) {
        collectCql(collector);
    } else {
        collectGenericInformationSchema(collector);
    }
}

CatalogDependencyObject focusObject(const CatalogNode &node) {
    CatalogDependencyObject focus;
    focus.kind = node.kind;
    focus.database = node.database;
    focus.schema = node.schema;
    focus.object = node.object.isEmpty() ? node.name : node.object;
    if (node.kind == "trigger") focus.container = node.key;
    return focus;
}
} // namespace

CatalogDependencyResult readCatalogDependencies(Database &database, const ConnectionProfile &profile,
                                                const CatalogNode &node, bool completeGraph,
                                                const Cancellation &cancel) {
    CatalogDependencyResult result;
    try {
        Collector collector(database, profile, cancel);
        const bool sqlite = profile.driver == K::SQLite || usesRemoteSqliteDialect(profile.driver);
        const QString sqliteSchema = node.schema.isEmpty() ? QStringLiteral("main") : node.schema;
        collector.scopeDatabase = sqlite ? sqliteSchema : isFileDatabase(profile.driver) ? QString{} :
            (node.database.isEmpty() ? profile.database : node.database);
        collector.scopeSchema = sqlite ? sqliteSchema : node.schema;
        collector.focus = focusObject(node);
        if (sqlite) {
            if (collector.focus.schema.isEmpty()) collector.focus.schema = sqliteSchema;
            if (collector.focus.database.isEmpty() || sameText(collector.focus.database, profile.database))
                collector.focus.database = sqliteSchema;
        }
        collector.focusOnly = !completeGraph;
        if (completeGraph)
            collector.warn("完整依赖图按当前数据库范围读取，系统 Schema 已排除。");
        collectByDriver(collector);
        if (collector.cancel->load()) throw Cancelled();
        if (!completeGraph) {
            QVector<CatalogDependencyEdge> filtered;
            for (const auto &edge : collector.edges)
                if (catalogDependencyMatches(edge.dependent, collector.focus) ||
                    catalogDependencyMatches(edge.referenced, collector.focus))
                    filtered << edge;
            collector.edges = std::move(filtered);
        }
        if (collector.edges.size() >= maxDependencyEdges) {
            collector.truncated = true;
            collector.warn("依赖关系数量达到上限，结果已截断。");
        }
        if (collector.parsed && !collector.metadata)
            collector.warn("数据库未提供依赖目录，依赖关系由对象定义解析得出。");
        else if (collector.parsed)
            collector.warn("部分依赖关系由对象定义解析补充。");
        if (collector.edges.isEmpty() && collector.warnings.isEmpty())
            collector.warn(completeGraph ? "当前数据库没有可读取的依赖关系。" :
                                           "此对象没有可读取的依赖关系。");
        result.edges = std::move(collector.edges);
        result.metadata = collector.metadata;
        result.truncated = collector.truncated;
        result.warning = collector.warnings.join(QStringLiteral(" "));
    } catch (const Cancelled &) {
        result.cancelled = true;
    } catch (const std::exception &error) {
        if (cancel->load()) result.cancelled = true;
        else result.error = QString::fromUtf8(error.what());
    }
    result.cancelled = result.cancelled || cancel->load();
    return result;
}

QString formatHumanReadableDependencyKind(const QString &rawKindCode) {
    static const QHash<QString, QString> kLabels{
        {"r", "Table"}, {"t0", "Table"}, {"u", "Table"}, {"table", "Table"},
        {"v", "View"}, {"view", "View"},
        {"m", "Materialized View"}, {"mv", "Materialized View"}, {"materialized view", "Materialized View"},
        {"f", "Foreign Key"}, {"fk", "Foreign Key"},
        {"p", "Routine"}, {"proc", "Routine"}, {"fn", "Routine"}, {"function", "Routine"},
        {"t", "Trigger"}, {"tr", "Trigger"}, {"trigger", "Trigger"},
        {"s0", "Sequence"}, {"s", "Sequence"}, {"sequence", "Sequence"},
        {"y", "Synonym"}, {"sn", "Synonym"}, {"synonym", "Synonym"}};
    const QString trimmed = rawKindCode.trimmed();
    return kLabels.value(trimmed.toLower(), trimmed);
}
} // namespace quesail

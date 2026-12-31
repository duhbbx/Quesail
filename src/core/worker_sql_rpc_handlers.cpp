#include "worker_sql_rpc_handlers.hpp"
#include "worker_protocol_ext.hpp"
#include "worker_diagnose_unused.hpp"
#include "quesail/worker_protocol.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/query_context.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace quesail {
namespace {
constexpr int kMaxScriptStatements = 200;
constexpr int kMaxWarmTablesPayload = 400;
} // namespace

int workerUtf8OffsetToUtf16(const QByteArray &utf8, std::size_t offset) {
    const std::size_t clamped = std::min<std::size_t>(offset, static_cast<std::size_t>(utf8.size()));
    return static_cast<int>(
        QString::fromUtf8(utf8.constData(), static_cast<int>(clamped)).size());
}

bool containsDdlKeyword(const QString &sqlText) {
    const QString up = QLatin1Char(' ') + sqlText.simplified().toUpper() + QLatin1Char(' ');
    return up.contains(QLatin1String(" CREATE ")) ||
           up.contains(QLatin1String(" ALTER ")) ||
           up.contains(QLatin1String(" DROP ")) ||
           up.contains(QLatin1String(" TRUNCATE ")) ||
           up.contains(QLatin1String(" RENAME "));
}

QJsonObject buildMetadataTablesSummary(const MetadataSnapshot &snapshot,
                                       int *tableCountOut,
                                       int *routineCountOut,
                                       const QString &preferredSchema) {
    QJsonObject tablesJson;
    QSet<QString> preferredUnqualified;
    const QString prefSch = preferredSchema.trimmed();
    int tables = 0, routines = 0;
    for (const auto &obj : snapshot.objects) {
        const QString kind = obj.kind.trimmed().toLower();
        if (kind == QLatin1String("function") || kind == QLatin1String("procedure") || kind == QLatin1String("package")) {
            ++routines;
            continue;
        }
        if (kind != QLatin1String("table") && kind != QLatin1String("view") &&
            kind != QLatin1String("materializedview") && kind != QLatin1String("materialized_view")) continue;
        ++tables;
        if (tables > kMaxWarmTablesPayload || obj.name.isEmpty()) continue;
        QJsonArray colsJson;
        for (const auto &col : obj.columns) { if (!col.name.isEmpty()) colsJson.append(col.name); }
        const bool isPreferred = !prefSch.isEmpty() && obj.schema.compare(prefSch, Qt::CaseInsensitive) == 0;
        if (!obj.schema.isEmpty()) tablesJson.insert(obj.schema + QLatin1Char('.') + obj.name, colsJson);
        const bool hadUnq = tablesJson.contains(obj.name);
        if (isPreferred || (!preferredUnqualified.contains(obj.name) && (!hadUnq || colsJson.size() > tablesJson.value(obj.name).toArray().size()))) {
            tablesJson.insert(obj.name, colsJson);
            if (isPreferred) preferredUnqualified.insert(obj.name);
        }
    }
    if (tableCountOut) *tableCountOut = tables;
    if (routineCountOut) *routineCountOut = routines;
    return tablesJson;
}

QString workerCompilerDiagnosticCodeKey(sql::compiler::DiagnosticCode code) {
    using DC = sql::compiler::DiagnosticCode;
    switch (code) {
    case DC::InvalidEncoding: return QStringLiteral("invalid_encoding");
    case DC::LexicalError: return QStringLiteral("lexical_error");
    case DC::ExpectedToken: return QStringLiteral("expected_token");
    case DC::UnsupportedSyntax: return QStringLiteral("unsupported_syntax");
    case DC::ResourceLimit: return QStringLiteral("resource_limit");
    case DC::DuplicateAlias: return QStringLiteral("duplicate_alias");
    case DC::UnknownTable: return QStringLiteral("unknown_table");
    case DC::UnknownColumn: return QStringLiteral("unknown_column");
    case DC::AmbiguousColumn: return QStringLiteral("ambiguous_column");
    case DC::InvalidQueryShape: return QStringLiteral("invalid_query_shape");
    case DC::Stopped: return QStringLiteral("stopped");
    case DC::UnknownRoutine: return QStringLiteral("unknown_routine");
    case DC::RoutineArgumentCount: return QStringLiteral("routine_argument_count");
    case DC::RoutineArgumentName: return QStringLiteral("routine_argument_name");
    case DC::CursorRuntime: return QStringLiteral("cursor_runtime");
    case DC::PreparedRuntime: return QStringLiteral("prepared_runtime");
    case DC::UnsupportedVersion: return QStringLiteral("unsupported_version");
    case DC::DynamicSqlRuntime: return QStringLiteral("dynamic_sql_runtime");
    case DC::UnknownParameter: return QStringLiteral("unknown_parameter");
    }
    return QStringLiteral("diagnostic");
}

QString workerCompilerDiagnosticSeverityKey(sql::compiler::DiagnosticCode code) {
    using DC = sql::compiler::DiagnosticCode;
    switch (code) {
    case DC::UnsupportedSyntax:
    case DC::ResourceLimit:
    case DC::Stopped:
    case DC::CursorRuntime:
    case DC::PreparedRuntime:
    case DC::DynamicSqlRuntime:
        return QStringLiteral("warning");
    default:
        return QStringLiteral("error");
    }
}

QJsonArray workerMapCompilerDiagnosticsJson(const Utf8LineIndex &lineIndex,
                                      const std::vector<sql::compiler::Diagnostic> &diags,
                                      std::size_t baseOffset) {
    QJsonArray arr;
    for (const auto &diag : diags) {
        const std::size_t startOff = baseOffset + diag.range.begin;
        const std::size_t endOff = baseOffset + std::max(diag.range.begin, diag.range.end);
        const auto [startLine, startCol] = lineIndex.lineAndColumn(startOff);
        const auto [endLine, endCol] = lineIndex.lineAndColumn(endOff);
        arr.append(QJsonObject{
            {QStringLiteral("severity"), workerCompilerDiagnosticSeverityKey(diag.code)},
            {QStringLiteral("line"), startLine},
            {QStringLiteral("column"), startCol},
            {QStringLiteral("endLine"), endLine},
            {QStringLiteral("endColumn"), endCol},
            {QStringLiteral("message"), QString::fromStdString(diag.message)},
            {QStringLiteral("code"), workerCompilerDiagnosticCodeKey(diag.code)},
        });
    }
    return arr;
}

QString workerUnquoteSqlIdentifierToken(const QString &raw) {
    if (raw.size() >= 2) {
        if (raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"'))) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return inner;
        }
        if (raw.startsWith(QLatin1Char('`')) && raw.endsWith(QLatin1Char('`'))) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("``"), QStringLiteral("`"));
            return inner;
        }
        if (raw.startsWith(QLatin1Char('[')) && raw.endsWith(QLatin1Char(']'))) {
            QString inner = raw.mid(1, raw.size() - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return raw;
}

bool workerIsSymbolIdentToken(const WorkerSymbolLexToken &tok) {
    return tok.kind == sql::TokenKind::Word || tok.kind == sql::TokenKind::Identifier;
}

bool isSymbolDotToken(const WorkerSymbolLexToken &tok) {
    return tok.kind == sql::TokenKind::Symbol && tok.raw == QLatin1String(".");
}

std::vector<WorkerSymbolLexToken> workerTokenizeSqlForSymbols(const QByteArray &sqlBytes, sql::Dialect dialect) {
    std::vector<WorkerSymbolLexToken> out;
    const std::string_view src(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
    const sql::LexResult lexed = sql::lex(src, dialect);
    out.reserve(lexed.tokens.size());
    for (const auto &tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        if (tok.begin > tok.end || tok.end > src.size())
            continue;
        const QString raw = QString::fromUtf8(
            sqlBytes.constData() + tok.begin,
            static_cast<int>(tok.end - tok.begin));
        QString text = (tok.kind == sql::TokenKind::Identifier)
            ? workerUnquoteSqlIdentifierToken(raw)
            : raw;
        out.push_back(WorkerSymbolLexToken{tok.kind, tok.begin, tok.end, raw, std::move(text)});
    }
    return out;
}

QStringList workerExtractSymbolChainAtCursor(const std::vector<WorkerSymbolLexToken> &tokens,
                                       std::size_t utf8Cursor,
                                       const QByteArray &sqlBytes,
                                       int &fromUtf16Out,
                                       int &toUtf16Out) {
    std::size_t hit = tokens.size();
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (!workerIsSymbolIdentToken(tokens[i]))
            continue;
        if (tokens[i].begin <= utf8Cursor && utf8Cursor <= tokens[i].end) {
            hit = i;
            if (utf8Cursor > tokens[i].begin && utf8Cursor < tokens[i].end)
                break;
        }
    }
    if (hit >= tokens.size())
        return {};

    std::size_t first = hit;
    std::size_t last = hit;
    while (first >= 2 && isSymbolDotToken(tokens[first - 1]) && workerIsSymbolIdentToken(tokens[first - 2]))
        first -= 2;
    while (last + 2 < tokens.size() && isSymbolDotToken(tokens[last + 1]) && workerIsSymbolIdentToken(tokens[last + 2]))
        last += 2;

    QStringList parts;
    for (std::size_t k = first; k <= last; k += 2) {
        if (!tokens[k].text.isEmpty())
            parts.append(tokens[k].text);
    }
    if (parts.isEmpty())
        return {};

    fromUtf16Out = workerUtf8OffsetToUtf16(sqlBytes, tokens[first].begin);
    toUtf16Out = workerUtf8OffsetToUtf16(sqlBytes, tokens[last].end);
    return parts;
}

bool isSqlAliasStopKeyword(const QString &upperWord) {
    static const QSet<QString> kStopKeywords{
        QStringLiteral("AS"), QStringLiteral("ON"), QStringLiteral("USING"),
        QStringLiteral("WHERE"), QStringLiteral("GROUP"), QStringLiteral("ORDER"),
        QStringLiteral("HAVING"), QStringLiteral("LIMIT"), QStringLiteral("OFFSET"),
        QStringLiteral("FETCH"), QStringLiteral("FOR"), QStringLiteral("LOCK"),
        QStringLiteral("UNION"), QStringLiteral("INTERSECT"), QStringLiteral("EXCEPT"),
        QStringLiteral("MINUS"), QStringLiteral("JOIN"), QStringLiteral("INNER"),
        QStringLiteral("LEFT"), QStringLiteral("RIGHT"), QStringLiteral("FULL"),
        QStringLiteral("CROSS"), QStringLiteral("NATURAL"), QStringLiteral("OUTER"),
        QStringLiteral("APPLY"), QStringLiteral("SET"), QStringLiteral("VALUES"),
        QStringLiteral("SELECT"), QStringLiteral("FROM"), QStringLiteral("INTO"),
        QStringLiteral("RETURNING"), QStringLiteral("WINDOW"), QStringLiteral("QUALIFY"),
        QStringLiteral("PREWHERE"), QStringLiteral("CONNECT"), QStringLiteral("START"),
        QStringLiteral("WITH"), QStringLiteral("PIVOT"), QStringLiteral("UNPIVOT"),
        QStringLiteral("TABLESAMPLE"), QStringLiteral("WHEN"), QStringLiteral("THEN"),
        QStringLiteral("ELSE"), QStringLiteral("END"), QStringLiteral("AND"),
        QStringLiteral("OR"), QStringLiteral("NOT"), QStringLiteral("IS"),
        QStringLiteral("NULL"), QStringLiteral("IN"), QStringLiteral("EXISTS"),
        QStringLiteral("BETWEEN"), QStringLiteral("LIKE"), QStringLiteral("ILIKE"),
    };
    return kStopKeywords.contains(upperWord);
}

void workerExtractSqlTableBindings(const std::vector<WorkerSymbolLexToken> &allTokens,
                             const std::vector<sql::StatementSpan> &spans,
                             std::size_t utf8Cursor,
                             QVector<QPair<QString, QString>> &referencedTablesOut,
                             QHash<QString, QPair<QString, QString>> &explicitAliasesOut,
                             QHash<QString, QPair<QString, QString>> &tableNamesOut) {
    std::size_t stmtBegin = 0;
    std::size_t stmtEnd = std::numeric_limits<std::size_t>::max();
    for (const auto &span : spans) {
        if (utf8Cursor >= span.begin && utf8Cursor <= span.end) {
            stmtBegin = span.begin;
            stmtEnd = span.end;
            break;
        }
    }

    std::vector<const WorkerSymbolLexToken *> tokens;
    tokens.reserve(allTokens.size());
    for (const auto &tok : allTokens) {
        if (tok.begin >= stmtBegin && tok.end <= stmtEnd)
            tokens.push_back(&tok);
    }

    const auto parseTableAndAlias = [&](std::size_t &idx) {
        if (idx >= tokens.size() || !workerIsSymbolIdentToken(*tokens[idx]))
            return;

        QStringList nameParts;
        nameParts.append(tokens[idx]->text);
        ++idx;
        while (idx + 1 < tokens.size() &&
               isSymbolDotToken(*tokens[idx]) &&
               workerIsSymbolIdentToken(*tokens[idx + 1]) &&
               nameParts.size() < 3) {
            nameParts.append(tokens[idx + 1]->text);
            idx += 2;
        }

        QString sch;
        QString tbl;
        if (nameParts.size() == 1) {
            tbl = nameParts[0];
        } else if (nameParts.size() == 2) {
            sch = nameParts[0];
            tbl = nameParts[1];
        } else {
            sch = nameParts[1];
            tbl = nameParts[2];
        }

        const QPair<QString, QString> ref{sch, tbl};
        referencedTablesOut.append(ref);
        const QString tblKey = tbl.toLower();
        if (!tableNamesOut.contains(tblKey))
            tableNamesOut.insert(tblKey, ref);

        if (idx < tokens.size() &&
            tokens[idx]->kind == sql::TokenKind::Word &&
            tokens[idx]->text.compare(QLatin1String("AS"), Qt::CaseInsensitive) == 0) {
            if (idx + 1 < tokens.size() && workerIsSymbolIdentToken(*tokens[idx + 1])) {
                explicitAliasesOut.insert(tokens[idx + 1]->text.toLower(), ref);
                idx += 2;
            }
        } else if (idx < tokens.size() && workerIsSymbolIdentToken(*tokens[idx])) {
            const bool isKw = (tokens[idx]->kind == sql::TokenKind::Word) &&
                isSqlAliasStopKeyword(tokens[idx]->text.toUpper());
            if (!isKw) {
                explicitAliasesOut.insert(tokens[idx]->text.toLower(), ref);
                ++idx;
            }
        }
    };

    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i]->kind != sql::TokenKind::Word)
            continue;
        const QString kw = tokens[i]->text.toUpper();
        const bool isFrom = (kw == QLatin1String("FROM"));
        const bool isTableIntro = isFrom ||
            kw == QLatin1String("JOIN") ||
            kw == QLatin1String("UPDATE") ||
            kw == QLatin1String("INTO");
        if (!isTableIntro)
            continue;

        std::size_t j = i + 1;
        parseTableAndAlias(j);
        while (isFrom && j < tokens.size() &&
               tokens[j]->kind == sql::TokenKind::Symbol &&
               tokens[j]->raw == QLatin1String(",")) {
            ++j;
            parseTableAndAlias(j);
        }
        if (j > i + 1)
            i = j - 1;
    }
}

QString workerNormalizeSymbolRelationKind(const QString &kind) {
    const QString k = kind.trimmed().toLower();
    if (k == QLatin1String("table"))
        return QStringLiteral("table");
    if (k == QLatin1String("view"))
        return QStringLiteral("view");
    if (k == QLatin1String("materializedview") || k == QLatin1String("materialized_view"))
        return QStringLiteral("materializedView");
    return {};
}

bool workerIsSymbolRoutineKind(const QString &kind) {
    const QString k = kind.trimmed().toLower();
    return k == QLatin1String("function") ||
           k == QLatin1String("procedure") ||
           k == QLatin1String("package") ||
           k == QLatin1String("package_function") ||
           k == QLatin1String("package_procedure");
}

QJsonObject workerMakeNotFoundSymbolInfoJson(int cursorUtf16) {
    return QJsonObject{
        {QStringLiteral("found"), false},
        {QStringLiteral("kind"), QString()},
        {QStringLiteral("schema"), QString()},
        {QStringLiteral("name"), QString()},
        {QStringLiteral("tableName"), QString()},
        {QStringLiteral("detail"), QString()},
        {QStringLiteral("comment"), QString()},
        {QStringLiteral("columns"), QJsonArray{}},
        {QStringLiteral("signature"), QString()},
        {QStringLiteral("targetKind"), QString()},
        {QStringLiteral("from"), cursorUtf16},
        {QStringLiteral("to"), cursorUtf16},
    };
}

QJsonObject handleWorkerFormatSql(const QJsonValue &id, const QJsonObject &params, const WorkerSqlRpcDeps &deps) {
    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("empty sql statement"));
    }

    DatabaseKind kind = DatabaseKind::SQLite;
    const QString driverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    if (!driverStr.isEmpty()) { kind = deps.parseDriver(driverStr); if (kind == DatabaseKind::Unknown) return deps.makeError(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams), QStringLiteral("unsupported driver")); }
    kind = resolveWorkerDialectOverride(params, kind, deps.parseDriver);

    const QByteArray utf8 = sql.toUtf8();
    const auto frontend = compilerProfileFor(kind, {});
    if (frontend) {
        sql::compiler::FormatStyle style;
        style.blankLinesBetweenStatements = 1;
        style.maxEmptyLines = 1; applyWorkerFormatStyleOptions(params, style);
        sql::compiler::FormatOptions options;
        options.allowIncompleteParentheses = true;
        options.language.extension = frontend->extension;
        if (kind == DatabaseKind::SQLite)
            configureSqliteCompiler(options.language);
        options.language.limits.sourceBytes = 1024 * 1024;
        options.maxOutputBytes = 4 * 1024 * 1024;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        options.shouldStop = [deadline] {
            return std::chrono::steady_clock::now() >= deadline;
        };
        try {
            const sql::compiler::FormatResult formattedResult = sql::cst::formatSqlPreferred(
                frontend->dialect,
                utf8.toStdString(),
                style,
                options);
            if (formattedResult.ok() && !formattedResult.sql.empty()) {
                return deps.makeSuccess(
                    id,
                    QJsonObject{
                        {QStringLiteral("formattedSql"),
                         QString::fromUtf8(formattedResult.sql.data(), static_cast<int>(formattedResult.sql.size()))},
                    });
            }
        } catch (...) {
            // Fall back to lexical formatter below on unexpected compiler errors.
        }
    }

    try {
        const sql::Dialect dialect = scriptDialect(kind);
        const std::string formatted = sql::format(
            std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())),
            dialect);

        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("formattedSql"), QString::fromUtf8(formatted.data(), static_cast<int>(formatted.size()))},
            });
    } catch (const std::exception &ex) {
        return deps.makeError(
            id,
            static_cast<int>(WorkerRpcErrorCode::ExecutionError),
            QString::fromUtf8(ex.what()));
    }
}


QJsonObject handleWorkerDiagnoseSql(const QJsonValue &id,
                                    const QJsonObject &params,
                                    const Cancellation &cancel,
                                    const WorkerSqlRpcDeps &deps) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (deps.parseProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    DatabaseKind kind = resolveWorkerDialectOverride(params, deps.parseDriver(params.value(QStringLiteral("driver")).toString()), deps.parseDriver);
    if (kind == DatabaseKind::Unknown && hasParsedProfile) kind = profile.driver;
    if (kind == DatabaseKind::Unknown) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }
    if (!params.value(QStringLiteral("sql")).isString()) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = deps.lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = deps.ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();

    if (sqlText.trimmed().isEmpty()) {
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("diagnostics"), QJsonArray{}},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
            });
    }

    auto versions = compilerServerVersions(profile);
    if (hasCatalog)
        versions = compilerVersionsWithMetadata(versions, kind, lookupDb, snapshot);
    const auto frontend = compilerProfileFor(kind, versions);
    if (!frontend) {
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("diagnostics"), QJsonArray{}},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
            });
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxDiagnoseTotalBytes = 2 * 1024 * 1024;
    constexpr std::size_t kMaxDiagnoseStatementBytes = 1024 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxDiagnoseTotalBytes) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 2 MiB diagnostic limit"));
    }

    const std::string_view source(sqlBytes.constData(), static_cast<std::size_t>(sqlBytes.size()));
    const sql::Dialect splitDialect = scriptDialect(kind);
    const auto spans = sql::splitStatements(
        source,
        splitDialect,
        {kMaxDiagnoseTotalBytes, static_cast<std::size_t>(kMaxScriptStatements)});

    const auto dialect = frontend->dialect;
    std::unique_ptr<MetadataCatalog> catalog;
    if (hasCatalog)
        catalog = std::make_unique<MetadataCatalog>(snapshot);

    const auto makeNames = [&] {
        sql::compiler::NameResolutionContext ctx;
        ctx.database = (hasCatalog && !snapshot->database.isEmpty())
            ? snapshot->database.toStdString()
            : lookupDb.toStdString();
        QString resolvedSchema = schema;
        if (resolvedSchema.isEmpty() && hasCatalog) {
            resolvedSchema = !snapshot->schema.isEmpty()
                ? snapshot->schema
                : (!snapshot->searchPath.isEmpty() ? snapshot->searchPath.first() : QString());
        }
        ctx.schema = resolvedSchema.toStdString();
        ctx.dialect = dialect;
        ctx.sqlServerScalarsComplete = (dialect == sql::compiler::Dialect::SQLServer);
        return ctx;
    };
    std::unique_ptr<sql::compiler::ScriptContext> declarations;
    try {
        declarations = std::make_unique<sql::compiler::ScriptContext>(
            dialect, catalog.get(), makeNames());
    } catch (const std::exception &) {
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("diagnostics"), QJsonArray{}},
                {QStringLiteral("statements"), QJsonArray{}},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
            });
    }

    const Utf8LineIndex lineIndex(sqlBytes);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    QElapsedTimer timer;
    timer.start();

    QJsonArray diagnosticsJson;
    QJsonArray statementsJson;

    const auto appendDiagnostic = [&](const sql::compiler::Diagnostic &diag, std::size_t baseOffset) {
        const std::size_t startOff = baseOffset + diag.range.begin, endOff = baseOffset + std::max(diag.range.begin, diag.range.end);
        const auto [startLine, startCol] = lineIndex.lineAndColumn(startOff);
        const auto [endLine, endCol] = lineIndex.lineAndColumn(endOff);
        QJsonObject obj{{QStringLiteral("severity"), workerCompilerDiagnosticSeverityKey(diag.code)}, {QStringLiteral("line"), startLine}, {QStringLiteral("column"), startCol}, {QStringLiteral("endLine"), endLine}, {QStringLiteral("endColumn"), endCol}, {QStringLiteral("message"), QString::fromStdString(diag.message)}, {QStringLiteral("code"), workerCompilerDiagnosticCodeKey(diag.code)}};
        appendDiagnosticQuickFixesJson(diag, baseOffset, obj);
        diagnosticsJson.append(obj);
    };

    for (std::size_t i = 0; i < spans.size(); ++i) {
        if (i >= 64 || timer.elapsed() >= 250)
            break;

        const auto span = spans[i];
        if (span.begin > span.end || span.end > source.size())
            break;

        std::size_t stmtOffset = span.begin;
        while (stmtOffset < span.end) {
            const char ch = source[stmtOffset];
            if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
                break;
            ++stmtOffset;
        }
        const auto [stmtLine, stmtCol] = lineIndex.lineAndColumn(stmtOffset);
        Q_UNUSED(stmtCol);

        QString stmtKind;
        QString stmtState = QStringLiteral("not_covered");
        QStringList stmtObjects;

        if (span.end - span.begin > kMaxDiagnoseStatementBytes) {
            stmtState = QStringLiteral("limit_reached");
            statementsJson.append(QJsonObject{
                {QStringLiteral("index"), static_cast<int>(i)},
                {QStringLiteral("line"), stmtLine},
                {QStringLiteral("kind"), QStringLiteral("SQL")},
                {QStringLiteral("state"), stmtState},
                {QStringLiteral("objects"), QJsonArray{}},
            });
            continue;
        }

        try {
            sql::compiler::LanguageOptions options;
            options.extension = frontend->extension;
            if (dialect == sql::compiler::Dialect::SQLServer)
                options.sqlServerResultAnalysis = sql::compiler::SqlServerResultAnalysis::EmbeddedBatches;
            if (kind == DatabaseKind::SQLite)
                configureSqliteCompiler(options);
            options.setServerVersions(versions);
            options.limits.sourceBytes = kMaxDiagnoseStatementBytes;
            options.limits.tokens = 40000;
            options.limits.nodes = 20000;
            options.limits.nesting = 64;
            options.limits.diagnostics = 20; options.unreferencedOutputLimit = 256;
            options.shouldStop = [deadline] {
                return std::chrono::steady_clock::now() >= deadline;
            };

            sql::compiler::NameResolutionContext names = makeNames();
            if (dialect == sql::compiler::Dialect::SQLServer || sql::compiler::isMySqlDialect(dialect)) {
                names = declarations->namesAtStatement(std::move(names));
                declarations->applyLanguageOptions(options);
            }

            const auto original = sql::statementSource(source, span, splitDialect);
            const bool mysqlTrigger = span.compound && isMySqlFamily(kind) &&
                sql::isCreateTrigger(original, sql::Dialect::MySQL);
            const bool nativeMySqlTrigger = mysqlTrigger && dialect == sql::compiler::Dialect::MySQL &&
                options.extension == sql::compiler::SqlExtension::None;
            const bool postgresTrigger = span.compound && dialect == sql::compiler::Dialect::PostgreSQL &&
                sql::isCreateTrigger(original, sql::Dialect::PostgreSQL);
            const bool oraclePackage = span.compound && (usesOracleSql(kind) || kind == DatabaseKind::HighGo) &&
                sql::isPackageSpecification(original, sql::Dialect::Oracle);

            if (span.compound && kind != DatabaseKind::SQLite &&
                (!mysqlTrigger || nativeMySqlTrigger) && !postgresTrigger && !oraclePackage) {
                const bool sqlServerControl = dialect == sql::compiler::Dialect::SQLServer &&
                    !sql::isCompoundDefinition(original, sql::Dialect::SQLServer);
                auto routine = sqlServerControl
                    ? sql::compiler::compileSqlServerBatch(std::string(original), options, declarations.get(), names)
                    : sql::compiler::compileRoutine(dialect, std::string(original), options, declarations.get(), names);
                stmtKind = QString::fromLatin1(sql::compiler::routineKindLabel(
                    routine, sqlServerControl, dialect == sql::compiler::Dialect::PostgreSQL));
                const auto summary = sql::compiler::inspectRoutineSummary(routine);

                if (routine.ok() && !sqlServerControl) {
                    if (auto error = declarations->observe(routine))
                        routine.diagnostics.push_back(*error);
                }

                if (routine.ok()) {
                    stmtState = QStringLiteral("parsed");
                    QStringList routineName;
                    for (const auto &part : summary.name)
                        routineName << QString::fromStdString(part);
                    if (!routineName.isEmpty())
                        stmtObjects << routineName.join(QLatin1Char('.')).left(256);
                    for (const auto &node : routine.model.nodes) {
                        for (const auto &query : node.code.queries) {
                            for (const auto &table : query.tables) {
                                if (!table.query && !table.pseudo && !table.name.empty() && stmtObjects.size() < 32) {
                                    QStringList parts;
                                    for (const auto &part : table.name)
                                        parts << QString::fromStdString(part);
                                    const QString name = parts.join(QLatin1Char('.')).left(256);
                                    if (!stmtObjects.contains(name))
                                        stmtObjects << name;
                                }
                            }
                        }
                    }
                } else {
                    stmtState = QStringLiteral("not_covered");
                    for (const auto &diag : routine.diagnostics) {
                        if (diag.code == sql::compiler::DiagnosticCode::ResourceLimit ||
                            diag.code == sql::compiler::DiagnosticCode::Stopped) {
                            stmtState = QStringLiteral("limit_reached");
                        }
                        appendDiagnostic(diag, span.begin);
                    }
                }
            } else {
                auto result = sql::compiler::compile(
                    dialect, std::string(original), options, declarations.get(), std::move(names));
                if (result->ok()) {
                    for (auto root : result->model.roots) {
                        if (auto error = declarations->observe(result->model, root))
                            result->diagnostics.push_back(*error);
                    }
                }
                if (!result->ok()) {
                    for (const auto &token : result->tokens) {
                        if (token.kind == sql::compiler::TokenKind::Word) {
                            const QString word = QString::fromStdString(token.value).toUpper();
                            if (QStringList{QStringLiteral("SET"), QStringLiteral("USE"), QStringLiteral("BEGIN"),
                                            QStringLiteral("START"), QStringLiteral("COMMIT"), QStringLiteral("ROLLBACK"),
                                            QStringLiteral("DISCARD"), QStringLiteral("DO")}.contains(word)) {
                                declarations->invalidate();
                            }
                            break;
                        }
                    }
                }
                for (const auto &token : result->tokens) {
                    if (token.kind == sql::compiler::TokenKind::Word) {
                        stmtKind = QString::fromStdString(token.value).toUpper();
                        break;
                    }
                }

                if (result->ok()) {
                    stmtState = QStringLiteral("parsed");
                    const auto &statement = result->model[result->model.roots.front() - 1];
                    stmtKind = QString::fromLatin1(statement.ext().sqliteMaintenance
                        ? sql::compiler::sqliteMaintenanceName(statement.ext().sqliteMaintenance->action)
                        : statement.ext().sqlServerExecute ? "EXEC"
                        : statement.ext().sqlServerBulkInsert ? "BULK INSERT"
                        : statement.ext().tiDbRecovery ? sql::compiler::tiDbRecoveryName(statement.ext().tiDbRecovery->action)
                        : sql::compiler::statementKindName(statement.kind));

                    for (const auto &query : result->model) {
                        if (query.ddl && stmtObjects.size() < 32) {
                            QStringList parts;
                            for (const auto &name : query.ddl->name)
                                parts << QString::fromStdString(name);
                            const QString joined = parts.join(QLatin1Char('.')).left(256);
                            if (!joined.isEmpty() && !stmtObjects.contains(joined))
                                stmtObjects << joined;
                        }
                        for (const auto &table : query.tables) {
                            if (!table.query && !table.pseudo && !table.name.empty() && stmtObjects.size() < 32) {
                                QStringList parts;
                                for (const auto &name : table.name)
                                    parts << QString::fromStdString(name);
                                const QString joined = parts.join(QLatin1Char('.')).left(256);
                                if (!stmtObjects.contains(joined))
                                    stmtObjects << joined;
                            }
                        }
                    }
                } else {
                    stmtState = QStringLiteral("not_covered");
                    for (const auto &diag : result->diagnostics) {
                        if (diag.code == sql::compiler::DiagnosticCode::ResourceLimit ||
                            diag.code == sql::compiler::DiagnosticCode::Stopped) {
                            stmtState = QStringLiteral("limit_reached");
                        }
                        appendDiagnostic(diag, span.begin);
                    }
                }
                if (result && result->syntaxValid) detail::appendWorkerUnreferencedOutputs(*result, span.begin, lineIndex, diagnosticsJson);
            }
        } catch (const std::exception &ex) {
            stmtState = QStringLiteral("not_covered");
            diagnosticsJson.append(QJsonObject{
                {QStringLiteral("severity"), QStringLiteral("warning")},
                {QStringLiteral("line"), stmtLine},
                {QStringLiteral("column"), 1},
                {QStringLiteral("endLine"), stmtLine},
                {QStringLiteral("endColumn"), 1},
                {QStringLiteral("message"), QString::fromUtf8(ex.what())},
                {QStringLiteral("code"), QStringLiteral("internal_error")},
            });
        }

        statementsJson.append(QJsonObject{
            {QStringLiteral("index"), static_cast<int>(i)},
            {QStringLiteral("line"), stmtLine},
            {QStringLiteral("kind"), stmtKind.isEmpty() ? QStringLiteral("SQL") : stmtKind},
            {QStringLiteral("state"), stmtState},
            {QStringLiteral("objects"), QJsonArray::fromStringList(stmtObjects)},
        });
    }

    return deps.makeSuccess(
        id,
        QJsonObject{
            {QStringLiteral("diagnostics"), diagnosticsJson},
            {QStringLiteral("statements"), statementsJson},
            {QStringLiteral("metadataFresh"), hasCatalog},
            {QStringLiteral("catalogObjectCount"), hasCatalog ? snapshot->objects.size() : 0},
        });
}


QJsonObject handleWorkerCompleteSql(const QJsonValue &id,
                                    const QJsonObject &params,
                                    const Cancellation &cancel,
                                    const WorkerSqlRpcDeps &deps) {
    ConnectionProfile profile;
    bool hasParsedProfile = false;
    if (params.value(QStringLiteral("profile")).isObject()) {
        QString profileErr;
        if (deps.parseProfile(params.value(QStringLiteral("profile")).toObject(),
                                         params.value(QStringLiteral("database")).toString(),
                                         profile,
                                         &profileErr)) {
            hasParsedProfile = true;
        }
    }

    DatabaseKind kind = resolveWorkerDialectOverride(params, deps.parseDriver(params.value(QStringLiteral("driver")).toString()), deps.parseDriver);
    if (kind == DatabaseKind::Unknown && hasParsedProfile) kind = profile.driver;
    if (kind == DatabaseKind::Unknown) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("unsupported or missing driver"));
    }
    if (!params.value(QStringLiteral("sql")).isString()) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql must be a string"));
    }

    const QString sqlText = params.value(QStringLiteral("sql")).toString();
    const int cursorUtf16 = std::clamp(params.value(QStringLiteral("cursor")).toInt(sqlText.size()), 0, static_cast<int>(sqlText.size()));
    const QString schema = params.value(QStringLiteral("schema")).toString().trimmed();
    const QString tenantUserId = params.value(QStringLiteral("tenantUserId")).toString().trimmed();
    QString connectionId = params.value(QStringLiteral("connectionId")).toString().trimmed();
    if (connectionId.isEmpty() && hasParsedProfile)
        connectionId = profile.id.trimmed();
    if (!hasParsedProfile) {
        profile.id = connectionId;
        profile.driver = kind;
        profile.database = params.value(QStringLiteral("database")).toString();
    } else if (profile.id.isEmpty()) {
        profile.id = connectionId;
    }

    const QString lookupDb = metadataDatabase(profile, params.value(QStringLiteral("database")).toString());
    const bool collectIfMissing = params.value(QStringLiteral("collectIfMissing")).toBool(false);
    MetadataSnapshotPtr snapshot = deps.lookupCachedMetadata(tenantUserId, connectionId, lookupDb, schema);
    if (!snapshot && collectIfMissing && hasParsedProfile) {
        snapshot = deps.ensureMetadataSnapshot(
            tenantUserId, profile, schema, cancel, false, nullptr, nullptr, nullptr);
    }
    const bool hasCatalog = snapshot && snapshot->usable();

    auto versions = compilerServerVersions(profile);
    if (hasCatalog)
        versions = compilerVersionsWithMetadata(versions, kind, lookupDb, snapshot);
    const auto frontend = compilerProfileFor(kind, versions);
    if (!frontend) {
        return deps.makeSuccess(
            id,
            QJsonObject{
                {QStringLiteral("from"), cursorUtf16},
                {QStringLiteral("to"), cursorUtf16},
                {QStringLiteral("metadataFresh"), hasCatalog},
                {QStringLiteral("parsedScope"), false},
                {QStringLiteral("suppressed"), false},
                {QStringLiteral("truncated"), false},
                {QStringLiteral("items"), QJsonArray{}},
            });
    }

    const QByteArray sqlBytes = sqlText.toUtf8();
    constexpr std::size_t kMaxCompleteSqlBytes = 512 * 1024;
    if (static_cast<std::size_t>(sqlBytes.size()) > kMaxCompleteSqlBytes) {
        return deps.makeError(id,
                                  static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                  QStringLiteral("sql exceeds 512 KiB completion limit"));
    }

    const std::size_t utf8Cursor = static_cast<std::size_t>(sqlText.left(cursorUtf16).toUtf8().size());

    std::size_t recentIdentBytes = 0;
    while (recentIdentBytes < utf8Cursor) {
        const unsigned char ch = static_cast<unsigned char>(
            sqlBytes.at(static_cast<int>(utf8Cursor - recentIdentBytes - 1)));
        const bool isIdent = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                             (ch >= '0' && ch <= '9') || ch == '_' || ch == '$';
        if (!isIdent)
            break;
        ++recentIdentBytes;
    }

    sql::compiler::CompletionOptions options;
    options.language.extension = frontend->extension;
    if (kind == DatabaseKind::SQLite)
        configureSqliteCompiler(options.language);
    options.language.setServerVersions(versions);
    options.language.limits.sourceBytes = kMaxCompleteSqlBytes;
    options.language.limits.tokens = 40000;
    options.language.limits.nodes = 20000;
    options.language.limits.nesting = 64;
    options.language.limits.diagnostics = 20;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
    options.language.shouldStop = [deadline, &cancel] {
        return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= deadline;
    };
    options.maxItems = static_cast<std::size_t>(std::clamp(params.value(QStringLiteral("maxItems")).toInt(128), 16, 160));
    options.recentInputBytes = recentIdentBytes;
    options.qualifyColumnsWithAlias = params.value(QStringLiteral("qualifyColumnsWithAlias")).toBool(false);
    options.automatic = params.value(QStringLiteral("automatic")).toBool(false);
    options.snippets = true;
    options.suggestSequenceNames = true;

    std::unique_ptr<MetadataCatalog> catalog;
    if (hasCatalog)
        catalog = std::make_unique<MetadataCatalog>(snapshot);

    sql::compiler::NameResolutionContext names;
    names.database = (hasCatalog && !snapshot->database.isEmpty())
        ? snapshot->database.toStdString()
        : lookupDb.toStdString();
    QString resolvedSchema = schema;
    if (resolvedSchema.isEmpty() && hasCatalog) {
        resolvedSchema = !snapshot->schema.isEmpty()
            ? snapshot->schema
            : (snapshot->searchPath.size() == 1 ? snapshot->searchPath.first() : QString());
    }
    names.schema = resolvedSchema.toStdString();
    names.dialect = frontend->dialect;
    names.sqlServerScalarsComplete = (frontend->dialect == sql::compiler::Dialect::SQLServer);

    sql::compiler::CompletionResult completed = sql::compiler::completeSql(
        frontend->dialect,
        sqlBytes.toStdString(),
        utf8Cursor,
        catalog.get(),
        std::move(names),
        std::move(options));

    QJsonArray itemsJson;
    for (const auto &item : completed.items) {
        const int itemFrom = workerUtf8OffsetToUtf16(sqlBytes, item.replacement.begin);
        const int itemTo = workerUtf8OffsetToUtf16(sqlBytes, item.replacement.end);
        const QByteArray insertBytes = QByteArray::fromStdString(item.insertText);
        const int itemCursorUtf16 = workerUtf8OffsetToUtf16(insertBytes, item.cursor);
        const int itemSelEndUtf16 = workerUtf8OffsetToUtf16(insertBytes, item.cursor + item.selection);
        const int itemSelectionUtf16 = std::max(0, itemSelEndUtf16 - itemCursorUtf16);
        itemsJson.append(QJsonObject{
            {QStringLiteral("label"), QString::fromStdString(item.label)},
            {QStringLiteral("insertText"), QString::fromUtf8(insertBytes)},
            {QStringLiteral("detail"), QString::fromStdString(item.detail)},
            {QStringLiteral("kind"), QString::fromLatin1(sql::compiler::completionKindName(item.kind))},
            {QStringLiteral("comment"), QString::fromStdString(item.comment)},
            {QStringLiteral("priority"), item.priority},
            {QStringLiteral("from"), itemFrom},
            {QStringLiteral("to"), itemTo},
            {QStringLiteral("cursor"), itemCursorUtf16},
            {QStringLiteral("selection"), itemSelectionUtf16},
        });
    }

    return deps.makeSuccess(
        id,
        QJsonObject{
            {QStringLiteral("from"), workerUtf8OffsetToUtf16(sqlBytes, completed.replacement.begin)},
            {QStringLiteral("to"), workerUtf8OffsetToUtf16(sqlBytes, completed.replacement.end)},
            {QStringLiteral("metadataFresh"), hasCatalog || completed.metadataFresh},
            {QStringLiteral("parsedScope"), completed.parsedScope},
            {QStringLiteral("suppressed"), completed.suppressed},
            {QStringLiteral("truncated"), completed.truncated},
            {QStringLiteral("items"), itemsJson},
        });
}


} // namespace quesail

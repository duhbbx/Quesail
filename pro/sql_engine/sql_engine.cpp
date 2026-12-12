#include "host_guard.hpp"
#include "quesail/pro_abi/quesail_pro_abi.h"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/outline.hpp"

#include <algorithm>
#include <string>

namespace {

using namespace quesail::pro_internal;
namespace sc = quesail::sql::compiler;

sc::Dialect resolveDialect(const char *key) {
    if (!key || !key[0])
        return sc::Dialect::PostgreSQL;
    if (const auto d = sc::parseDialect(key))
        return *d;
    return sc::Dialect::PostgreSQL;
}

JsonValue jsonStr(std::string s) {
    JsonValue v;
    v.type = JsonValue::Type::String;
    v.strVal = std::move(s);
    return v;
}

JsonValue jsonInt(int64_t x) {
    JsonValue v;
    v.type = JsonValue::Type::Int;
    v.intVal = x;
    return v;
}

JsonValue jsonBool(bool b) {
    JsonValue v;
    v.type = JsonValue::Type::Bool;
    v.boolVal = b;
    return v;
}

JsonValue serializeOutlineNode(const sc::SqlOutlineNode &node) {
    JsonValue obj;
    obj.type = JsonValue::Type::Object;
    obj.objVal["label"] = jsonStr(node.label);
    obj.objVal["begin"] = jsonInt(static_cast<int64_t>(node.range.begin));
    obj.objVal["end"] = jsonInt(static_cast<int64_t>(node.range.end));
    obj.objVal["recovered"] = jsonBool(node.recovered);
    JsonValue children;
    children.type = JsonValue::Type::Array;
    for (const auto &ch : node.children)
        children.arrVal.push_back(serializeOutlineNode(ch));
    obj.objVal["children"] = std::move(children);
    return obj;
}

void sqlFreeString(char *s) {
    freeCString(s);
}

QuesailProStatus sqlDiagnoseJson(QuesailProSession *session,
                                 const char *dialectKey,
                                 const char *sqlUtf8,
                                 char **outJson) {
    if (outJson) *outJson = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!sqlUtf8 || !outJson)
        return QS_PRO_ERR_INVALID_ARG;

    const auto dialect = resolveDialect(dialectKey);
    const std::string sql(sqlUtf8);
    const sc::ScriptCheckResult check = sc::checkSqlScript(dialect, sql);
    const sc::SourceBuffer buf(sql);

    JsonValue diags;
    diags.type = JsonValue::Type::Array;
    for (const auto &d : check.diagnostics) {
        const auto pos = buf.position(d.range.begin);
        JsonValue item;
        item.type = JsonValue::Type::Object;
        item.objVal["begin"] = jsonInt(static_cast<int64_t>(d.range.begin));
        item.objVal["end"] = jsonInt(static_cast<int64_t>(d.range.end));
        item.objVal["line"] = jsonInt(static_cast<int64_t>(pos.line));
        item.objVal["column"] = jsonInt(static_cast<int64_t>(pos.byteColumn));
        item.objVal["message"] = jsonStr(d.message);
        diags.arrVal.push_back(std::move(item));
    }

    JsonValue root;
    root.type = JsonValue::Type::Object;
    root.objVal["ok"] = jsonBool(check.ok());
    root.objVal["statements"] = jsonInt(static_cast<int64_t>(check.statements));
    root.objVal["routines"] = jsonInt(static_cast<int64_t>(check.routines));
    root.objVal["diagnostics"] = std::move(diags);
    setOutString(outJson, dumpJson(root));
    return QS_PRO_OK;
}

QuesailProStatus sqlCompleteJson(QuesailProSession *session,
                                 const char *dialectKey,
                                 const char *sqlUtf8,
                                 int32_t cursorOffset,
                                 char **outJson) {
    if (outJson) *outJson = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!sqlUtf8 || !outJson)
        return QS_PRO_ERR_INVALID_ARG;

    const std::string sql(sqlUtf8);
    const size_t clampedCursor = std::min(sql.size(), static_cast<size_t>(std::max(0, cursorOffset)));
    const sc::CompletionResult res = sc::completeSql(resolveDialect(dialectKey), sql, clampedCursor);

    JsonValue items;
    items.type = JsonValue::Type::Array;
    for (const auto &it : res.items) {
        JsonValue obj;
        obj.type = JsonValue::Type::Object;
        obj.objVal["label"] = jsonStr(it.label);
        obj.objVal["insert_text"] = jsonStr(it.insertText);
        obj.objVal["detail"] = jsonStr(it.detail);
        obj.objVal["kind"] = jsonStr(sc::completionKindName(it.kind));
        obj.objVal["priority"] = jsonInt(it.priority);
        items.arrVal.push_back(std::move(obj));
    }

    JsonValue root;
    root.type = JsonValue::Type::Object;
    root.objVal["replace_begin"] = jsonInt(static_cast<int64_t>(res.replacement.begin));
    root.objVal["replace_end"] = jsonInt(static_cast<int64_t>(res.replacement.end));
    root.objVal["items"] = std::move(items);
    setOutString(outJson, dumpJson(root));
    return QS_PRO_OK;
}

QuesailProStatus sqlOutlineJson(QuesailProSession *session,
                                const char *dialectKey,
                                const char *sqlUtf8,
                                char **outJson) {
    if (outJson) *outJson = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!sqlUtf8 || !outJson)
        return QS_PRO_ERR_INVALID_ARG;

    const sc::SqlOutline outline = sc::outlineSql(resolveDialect(dialectKey), std::string(sqlUtf8));
    JsonValue roots;
    roots.type = JsonValue::Type::Array;
    for (const auto &n : outline.roots)
        roots.arrVal.push_back(serializeOutlineNode(n));

    JsonValue root;
    root.type = JsonValue::Type::Object;
    root.objVal["partial"] = jsonBool(outline.partial);
    root.objVal["truncated"] = jsonBool(outline.truncated);
    root.objVal["roots"] = std::move(roots);
    setOutString(outJson, dumpJson(root));
    return QS_PRO_OK;
}

QuesailProStatus sqlFormatSql(QuesailProSession *session,
                              const char *dialectKey,
                              const char *sqlUtf8,
                              char **outSql) {
    if (outSql) *outSql = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!sqlUtf8 || !outSql)
        return QS_PRO_ERR_INVALID_ARG;

    const sc::FormatResult res = sc::formatSql(resolveDialect(dialectKey), std::string(sqlUtf8));
    setOutString(outSql, res.sql.empty() ? std::string(sqlUtf8) : res.sql);
    return QS_PRO_OK;
}

QuesailProStatus sqlConvertJson(QuesailProSession *session,
                                const char *sourceDialectKey,
                                const char *targetDialectKey,
                                const char *sqlUtf8,
                                char **outJson) {
    if (outJson) *outJson = nullptr;
    if (const auto st = validateSession(session); st != QS_PRO_OK)
        return st;
    if (!sqlUtf8 || !outJson)
        return QS_PRO_ERR_INVALID_ARG;

    sc::ConversionOptions opts;
    opts.maxModelBytes = 0;
    const sc::ConversionResult conv = sc::convertSql(
        resolveDialect(sourceDialectKey), resolveDialect(targetDialectKey), std::string(sqlUtf8), opts);

    JsonValue notes;
    notes.type = JsonValue::Type::Array;
    for (const auto &n : conv.notes)
        notes.arrVal.push_back(jsonStr(n));

    JsonValue diags;
    diags.type = JsonValue::Type::Array;
    for (const auto &d : conv.diagnostics)
        diags.arrVal.push_back(jsonStr(d.message));

    JsonValue root;
    root.type = JsonValue::Type::Object;
    root.objVal["ok"] = jsonBool(conv.ok());
    root.objVal["sql"] = jsonStr(conv.sql);
    root.objVal["changes"] = jsonInt(static_cast<int64_t>(conv.changes.size()));
    root.objVal["notes"] = std::move(notes);
    root.objVal["diagnostics"] = std::move(diags);
    setOutString(outJson, dumpJson(root));
    return QS_PRO_OK;
}

const QuesailSqlEngineApiV1 kSqlEngineApi = {
    QUESAIL_PRO_ABI_VERSION,
    &sqlFreeString,
    &sqlDiagnoseJson,
    &sqlCompleteJson,
    &sqlOutlineJson,
    &sqlFormatSql,
    &sqlConvertJson,
};

} // namespace

extern "C" QUESAIL_PRO_EXPORT QuesailProStatus quesail_sql_engine_bootstrap(uint32_t requested_abi,
                                                                           const char *host_context_json,
                                                                           QuesailProSession **out_session,
                                                                           const QuesailSqlEngineApiV1 **out_api) {
    if (!out_api)
        return QS_PRO_ERR_INVALID_ARG;
    *out_api = nullptr;
    const QuesailProStatus st = verifyHostAndCreateSession(requested_abi, host_context_json, out_session);
    if (st != QS_PRO_OK)
        return st;
    *out_api = &kSqlEngineApi;
    return QS_PRO_OK;
}

#include "worker_sql_outline.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql_folding.hpp"
#include "quesail/worker_protocol.hpp"

#include <QByteArray>
#include <QJsonArray>

#include <algorithm>
#include <chrono>
#include <vector>

namespace quesail {
namespace {

constexpr int kOutlineMaxSourceBytes = 1024 * 1024;
constexpr std::size_t kOutlineMaxNodes = 2000;
constexpr std::size_t kOutlineMaxTokens = 60000;
constexpr std::size_t kOutlineMaxNesting = 40;
constexpr int kOutlineDeadlineMs = 450;

QJsonObject serializeOutlineNode(const sql::compiler::SqlOutlineNode &node,
                                 const std::vector<int> &utf16Offsets,
                                 const std::vector<int> &lineNumbers) {
    const std::size_t maxIdx = utf16Offsets.empty() ? 0 : utf16Offsets.size() - 1;
    const std::size_t beginByte = std::min(node.range.begin, maxIdx);
    const std::size_t endByte = std::min(std::max(node.range.end, beginByte), maxIdx);
    const std::size_t endLineByte = endByte > beginByte ? endByte - 1 : beginByte;

    QJsonArray children;
    for (const auto &child : node.children) {
        children.append(serializeOutlineNode(child, utf16Offsets, lineNumbers));
    }

    QJsonObject obj{
        {QStringLiteral("label"),
         QString::fromUtf8(node.label.data(), static_cast<int>(node.label.size()))},
        {QStringLiteral("begin"), utf16Offsets.empty() ? 0 : utf16Offsets[beginByte]},
        {QStringLiteral("end"), utf16Offsets.empty() ? 0 : utf16Offsets[endByte]},
        {QStringLiteral("line"), lineNumbers.empty() ? 1 : lineNumbers[beginByte]},
        {QStringLiteral("endLine"), lineNumbers.empty() ? 1 : lineNumbers[endLineByte]},
        {QStringLiteral("recovered"), node.recovered},
    };
    if (!children.isEmpty()) {
        obj.insert(QStringLiteral("children"), children);
    }
    return obj;
}

QString foldKindKey(SqlFoldKind kind) {
    switch (kind) {
    case SqlFoldKind::Statement:
        return QStringLiteral("statement");
    case SqlFoldKind::Cte:
        return QStringLiteral("cte");
    case SqlFoldKind::Subquery:
        return QStringLiteral("subquery");
    case SqlFoldKind::Block:
        return QStringLiteral("block");
    case SqlFoldKind::Comment:
        return QStringLiteral("comment");
    case SqlFoldKind::NamedRegion:
        return QStringLiteral("region");
    case SqlFoldKind::Join:
        return QStringLiteral("join");
    }
    return QStringLiteral("statement");
}

QJsonArray collectSqlFoldsJson(const QString &sql, DatabaseKind kind) {
    QJsonArray folds;
    try {
        const QVector<SqlFoldRegion> regions = sqlEditorFoldRegions(sql, scriptDialect(kind));
        for (const auto &r : regions) {
            if (r.endLine <= r.startLine)
                continue;
            folds.append(QJsonObject{
                {QStringLiteral("startLine"), r.startLine + 1},
                {QStringLiteral("endLine"), r.endLine + 1},
                {QStringLiteral("kind"), foldKindKey(r.kind)},
                {QStringLiteral("label"), r.label},
            });
        }
    } catch (...) {
        // Return best-effort empty fold list on unexpected lexer errors.
    }
    return folds;
}

QJsonObject emptyOutlineResult(bool partial = false, bool truncated = false, QJsonArray folds = {}) {
    return QJsonObject{
        {QStringLiteral("roots"), QJsonArray{}},
        {QStringLiteral("folds"), std::move(folds)},
        {QStringLiteral("partial"), partial},
        {QStringLiteral("truncated"), truncated},
    };
}

} // namespace

QJsonObject handleWorkerOutlineSql(const QJsonValue &id,
                                   const QJsonObject &params,
                                   DatabaseKind (*parseDriverKind)(const QString &),
                                   QJsonObject (*makeSuccess)(const QJsonValue &, const QJsonValue &),
                                   QJsonObject (*makeError)(const QJsonValue &, int, const QString &)) {
    const QString sql = params.value(QStringLiteral("sql")).toString();
    if (sql.trimmed().isEmpty()) {
        return makeSuccess(id, emptyOutlineResult());
    }

    DatabaseKind kind = DatabaseKind::SQLite;
    const QString driverStr = params.value(QStringLiteral("driver")).toString().trimmed();
    if (!driverStr.isEmpty() && parseDriverKind != nullptr) {
        kind = parseDriverKind(driverStr);
        if (kind == DatabaseKind::Unknown) {
            return makeError(id,
                             static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                             QStringLiteral("unsupported driver"));
        }
    }

    const auto frontend = compilerProfileFor(kind, {});
    if (!frontend) {
        return makeSuccess(id, emptyOutlineResult());
    }

    const QByteArray utf8 = sql.toUtf8();
    if (utf8.size() > kOutlineMaxSourceBytes) {
        return makeSuccess(id, emptyOutlineResult(false, true));
    }

    sql::compiler::LanguageOptions options;
    options.extension = frontend->extension;
    if (kind == DatabaseKind::SQLite) {
        configureSqliteCompiler(options);
    }
    options.limits.sourceBytes = static_cast<std::size_t>(kOutlineMaxSourceBytes);
    options.limits.nodes = kOutlineMaxNodes;
    options.limits.tokens = kOutlineMaxTokens;
    options.limits.nesting = kOutlineMaxNesting;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kOutlineDeadlineMs);
    options.shouldStop = [deadline] {
        return std::chrono::steady_clock::now() >= deadline;
    };

    const QJsonArray folds = collectSqlFoldsJson(sql, kind);
    try {
        const sql::compiler::SqlOutline outline =
            sql::compiler::outlineSql(frontend->dialect, utf8.toStdString(), options);
        if (outline.roots.empty()) {
            return makeSuccess(id, emptyOutlineResult(outline.partial, outline.truncated, folds));
        }

        const std::size_t byteLen = static_cast<std::size_t>(utf8.size());
        std::vector<int> utf16Offsets(byteLen + 1, 0);
        std::vector<int> lineNumbers(byteLen + 1, 1);
        int utf16 = 0;
        int line = 1;
        for (std::size_t i = 0; i < byteLen; ++i) {
            const auto ch = static_cast<unsigned char>(utf8.at(static_cast<int>(i)));
            utf16Offsets[i] = utf16;
            lineNumbers[i] = line;
            if ((ch & 0xC0u) != 0x80u) {
                utf16 += ch >= 0xF0u ? 2 : 1;
            }
            if (ch == '\n') {
                ++line;
            }
        }
        utf16Offsets[byteLen] = utf16;
        lineNumbers[byteLen] = line;

        QJsonArray roots;
        for (const auto &node : outline.roots) {
            roots.append(serializeOutlineNode(node, utf16Offsets, lineNumbers));
        }
        return makeSuccess(id,
                           QJsonObject{
                               {QStringLiteral("roots"), roots},
                               {QStringLiteral("folds"), folds},
                               {QStringLiteral("partial"), outline.partial},
                               {QStringLiteral("truncated"), outline.truncated},
                           });
    } catch (...) {
        return makeSuccess(id, emptyOutlineResult(true, false, folds));
    }
}

} // namespace quesail

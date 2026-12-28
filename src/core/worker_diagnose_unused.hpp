#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <cstddef>

namespace quesail::detail {

template <typename LineIndex>
inline void appendWorkerUnreferencedOutputs(const sql::compiler::Compilation &result,
                                            std::size_t baseOffset,
                                            const LineIndex &lineIndex,
                                            QJsonArray &diagnosticsJson) {
    if (!result.syntaxValid || result.unreferencedOutputs.empty())
        return;
    const QString msg = QStringLiteral("CTE 或子查询中定义的该字段未在外部查询中使用，可移除以简化查询。");
    const auto emitRange = [&](const sql::compiler::SourceRange &r) {
        if (r.begin >= r.end)
            return;
        const auto [startLine, startCol] = lineIndex.lineAndColumn(baseOffset + r.begin);
        const auto [endLine, endCol] = lineIndex.lineAndColumn(baseOffset + std::max(r.begin, r.end));
        diagnosticsJson.append(QJsonObject{
            {QStringLiteral("severity"), QStringLiteral("info")},
            {QStringLiteral("line"), startLine},
            {QStringLiteral("column"), startCol},
            {QStringLiteral("endLine"), endLine},
            {QStringLiteral("endColumn"), endCol},
            {QStringLiteral("message"), msg},
            {QStringLiteral("code"), QStringLiteral("QSQL085")},
            {QStringLiteral("unnecessary"), true},
        });
    };
    for (const auto &entry : result.unreferencedOutputs) {
        emitRange(entry.range);
        if (entry.declaredName.begin < entry.declaredName.end &&
            (entry.declaredName.end <= entry.range.begin || entry.range.end <= entry.declaredName.begin)) {
            emitRange(entry.declaredName);
        }
    }
}

} // namespace quesail::detail

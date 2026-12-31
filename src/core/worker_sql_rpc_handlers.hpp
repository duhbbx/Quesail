// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql.hpp"
#include "quesail/types.hpp"
#include "worker_web_sync_rpc.hpp"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QPair>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <vector>

namespace quesail {

struct WorkerSqlRpcDeps {
    DatabaseKind (*parseDriver)(const QString &) = nullptr;
    std::function<bool(const QJsonObject &, const QString &, ConnectionProfile &, QString *)> parseProfile;
    std::function<QJsonObject(const QJsonValue &, const QJsonValue &)> makeSuccess;
    std::function<QJsonObject(const QJsonValue &, int, const QString &)> makeError;
    std::function<MetadataSnapshotPtr(const QString &, const QString &, const QString &, const QString &)> lookupCachedMetadata;
    std::function<MetadataSnapshotPtr(const QString &, const ConnectionProfile &, const QString &, const Cancellation &, bool, bool *, QString *, bool *)> ensureMetadataSnapshot;
};

struct Utf8LineIndex {
    QByteArray bytes;
    std::vector<std::size_t> lineStarts{0};

    explicit Utf8LineIndex(QByteArray utf8) : bytes(std::move(utf8)) {
        const std::size_t n = static_cast<std::size_t>(bytes.size());
        for (std::size_t i = 0; i < n; ++i) {
            if (bytes.at(static_cast<int>(i)) == '\r') {
                if (i + 1 < n && bytes.at(static_cast<int>(i + 1)) == '\n')
                    ++i;
                lineStarts.push_back(i + 1);
            } else if (bytes.at(static_cast<int>(i)) == '\n') {
                lineStarts.push_back(i + 1);
            }
        }
    }

    QPair<int, int> lineAndColumn(std::size_t offset) const {
        const std::size_t n = static_cast<std::size_t>(bytes.size());
        offset = std::min(offset, n);
        const auto it = std::upper_bound(lineStarts.begin(), lineStarts.end(), offset);
        const int line = static_cast<int>(it - lineStarts.begin());
        const std::size_t lineStart = lineStarts[static_cast<std::size_t>(line - 1)];
        const int utf16Col = 1 + QString::fromUtf8(
            bytes.constData() + lineStart,
            static_cast<int>(offset - lineStart)).size();
        return {line, utf16Col};
    }
};

struct WorkerSymbolLexToken {
    quesail::sql::TokenKind kind = quesail::sql::TokenKind::Word;
    std::size_t begin = 0;
    std::size_t end = 0;
    QString raw;
    QString text;
};

int workerUtf8OffsetToUtf16(const QByteArray &utf8, std::size_t offset);
bool containsDdlKeyword(const QString &sql);
QJsonObject buildMetadataTablesSummary(const MetadataSnapshot &snapshot,
                                       int *tableCountOut = nullptr,
                                       int *routineCountOut = nullptr,
                                       const QString &schemaFilter = {});
QString workerCompilerDiagnosticCodeKey(quesail::sql::compiler::DiagnosticCode code);
QString workerCompilerDiagnosticSeverityKey(quesail::sql::compiler::DiagnosticCode code);
QJsonArray workerMapCompilerDiagnosticsJson(const Utf8LineIndex &lineIndex,
                                            const std::vector<quesail::sql::compiler::Diagnostic> &diags,
                                            std::size_t baseOffset = 0);
QString workerUnquoteSqlIdentifierToken(const QString &raw);
std::vector<WorkerSymbolLexToken> workerTokenizeSqlForSymbols(const QByteArray &sqlBytes, quesail::sql::Dialect dialect);
QStringList workerExtractSymbolChainAtCursor(const std::vector<WorkerSymbolLexToken> &tokens,
                                             std::size_t utf8Cursor,
                                             const QByteArray &sqlBytes,
                                             int &fromUtf16Out,
                                             int &toUtf16Out);
void workerExtractSqlTableBindings(const std::vector<WorkerSymbolLexToken> &allTokens,
                                   const std::vector<quesail::sql::StatementSpan> &spans,
                                   std::size_t utf8Cursor,
                                   QVector<QPair<QString, QString>> &referencedTablesOut,
                                   QHash<QString, QPair<QString, QString>> &explicitAliasesOut,
                                   QHash<QString, QPair<QString, QString>> &tableNamesOut);
bool workerIsSymbolIdentToken(const WorkerSymbolLexToken &tok);
bool workerIsSymbolRoutineKind(const QString &kind);
QString workerNormalizeSymbolRelationKind(const QString &kind);
QJsonObject workerMakeNotFoundSymbolInfoJson(int cursorUtf16);

QJsonObject handleWorkerFormatSql(const QJsonValue &id, const QJsonObject &params, const WorkerSqlRpcDeps &deps);
QJsonObject handleWorkerDiagnoseSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel, const WorkerSqlRpcDeps &deps);
QJsonObject handleWorkerCompleteSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel, const WorkerSqlRpcDeps &deps);
QJsonObject handleWorkerSymbolInfo(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel, const WorkerSqlRpcDeps &deps);
QJsonObject handleWorkerOptimizeSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel, const WorkerSqlRpcDeps &deps);
QJsonObject handleWorkerConvertSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel, const WorkerSqlRpcDeps &deps);

} // namespace quesail

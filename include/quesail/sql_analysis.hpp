// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <QStringList>
#include <QVector>
#include <QJsonObject>
#include <QByteArray>

namespace quesail {
enum class SqlAnalysisState { Parsed, NotCovered, LimitReached, Stopped };
// Only destinations of catalog writes, never the relations read by a
// view, CTAS or LIKE clause. Bound the set even across a long transaction.
struct CatalogDatabaseSet {
    QStringList names;
    bool overflow = false;
    void add(const QString &name) {
        if (overflow || name.isEmpty() || names.contains(name)) return;
        if (names.size() >= 64 || name.size() > 256) {
            names.clear();
            overflow = true;
        } else {
            names.push_back(name);
        }
    }
    void merge(const CatalogDatabaseSet &other) {
        if (other.overflow) {
            names.clear();
            overflow = true;
        } else {
            for (const auto &name : other.names) add(name);
        }
    }
};
struct SqlStatementAnalysis {
    int index = 0; // Same zero-based index as the authoritative execution splitter.
    SqlAnalysisState state = SqlAnalysisState::NotCovered;
    QString kind, detail;
    QString generatedSql,generationDetail;
    QJsonObject unifiedAst; // Owning Model JSON; no driver/session handles.
    int sourceBegin=0;
    bool astTruncated=false;
    bool explainCreatesObject=false, explainCreatesTemporaryObject=false;
    QStringList objects;
    int queries = 0, expressions = 0;
    int line = 1, byteColumn = 1;
    // Resolved from the model. A USE takes effect only after execution.
    QString useDatabase;
    CatalogDatabaseSet ddlDatabases;
    bool ddlUsesSessionDatabase = false;
};
struct SqlExecutionAnalysis {
    QVector<SqlStatementAnalysis> statements;
    int totalStatements = 0;
    QByteArray sourceHash;
    qint64 elapsedMs = 0;
    qint64 payloadBytes = 0;
    bool truncated = false;
};
} // namespace quesail

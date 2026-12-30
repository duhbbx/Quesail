// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

constexpr qint64 kNessieMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kNessieHttpTimeoutMs = 12000;
constexpr int kLanceDefaultMaxTables = 200;
constexpr int kLanceMaxTablesLimit = 2000;

// ---------------------------------------------------------------------------
// Project Nessie (v2 REST API)
// ---------------------------------------------------------------------------

struct NessieReference {
    QString type; // "BRANCH" or "TAG"
    QString name;
    QString hash;
};

struct NessieEntry {
    QString type;
    QString name;
    QStringList elements;
    QString metadataLocation;
};

struct NessieCommit {
    QString hash;
    QString author;
    QString committer;
    QString message;
    QString commitTime;
};

struct NessieOpResult {
    bool ok = false;
    QString message;
    QString error;
};

// Pure URL & JSON helpers
QString buildNessieBaseUrl(const ConnectionProfile &profile);
QVector<NessieReference> parseNessieReferencesJson(const QByteArray &json);
QVector<NessieEntry> parseNessieEntriesJson(const QByteArray &json);
QVector<NessieCommit> parseNessieHistoryJson(const QByteArray &json);

// Runtime HTTP operations (worker-thread safe; credentials stay in memory only)
NessieOpResult testNessieConnection(const ConnectionProfile &profile);
QVector<NessieReference> listNessieReferences(const ConnectionProfile &profile,
                                              QString *error = nullptr);
QVector<NessieEntry> listNessieEntries(const ConnectionProfile &profile,
                                       const QString &ref,
                                       QString *error = nullptr);
QVector<NessieCommit> listNessieCommits(const ConnectionProfile &profile,
                                        const QString &ref,
                                        int maxRecords = 50,
                                        QString *error = nullptr);
NessieOpResult createNessieReference(const ConnectionProfile &profile,
                                     const QString &name,
                                     const QString &sourceRef,
                                     const QString &sourceHash,
                                     bool isTag = false);

// ---------------------------------------------------------------------------
// LanceDB (local `.lance` directory inspector)
// ---------------------------------------------------------------------------

struct LanceTableInfo {
    QString name;
    QString path;
    int versionCount = 0;
    int fragmentCount = 0;
    int indexCount = 0;
    qint64 totalBytes = 0;
    QString latestManifest;
    QDateTime modifiedAt;
};

struct LanceScanResult {
    QString rootPath;
    QVector<LanceTableInfo> tables;
    QString error;
};

LanceScanResult scanLanceDbDirectory(const QString &rootPath,
                                     int maxTables = kLanceDefaultMaxTables);
QString buildLanceDbDuckDbSnippet(const LanceTableInfo &table);
QString buildLanceDbPythonSnippet(const LanceTableInfo &table);

// ---------------------------------------------------------------------------
// FalkorDB (RESP graph helpers)
// ---------------------------------------------------------------------------

bool detectFalkorDbFromInfo(const QString &infoText, QString *versionOut = nullptr);
QStringList buildFalkorGraphQueryArgs(const QString &graphName,
                                      const QString &cypher,
                                      bool readOnly = false);
QString formatFalkorCypherSnippet(const QString &label);

} // namespace quesail

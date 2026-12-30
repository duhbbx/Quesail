// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

constexpr int kVespaDefaultPort = 8080;
constexpr qint64 kVespaMaxResponseBytes = 8 * 1024 * 1024;
constexpr int kVespaDefaultTimeoutMs = 15000;
constexpr int kVespaDefaultHits = 20;
constexpr int kVespaMaxHits = 400;
constexpr int kVespaMaxComponents = 2000;

struct VespaHealthInfo {
    bool ok = false;
    QString status;
    int statusCode = 0;
    QString message;
    QByteArray rawJson;
    QString error;
};

struct VespaComponentEntry {
    QString category;
    QString id;
    QString className;
    QString bundle;
    QString details;
};

struct VespaApplicationStatus {
    bool ok = false;
    QString clusterSummary;
    QVector<VespaComponentEntry> entries;
    bool truncated = false;
    QByteArray rawJson;
    QString error;
};

struct VespaHit {
    QString id;
    double relevance = 0.0;
    QString source;
    QVariantMap fields;
    QString fieldsSummary;
    QByteArray rawJson;
};

struct VespaSearchResult {
    bool ok = false;
    qint64 totalCount = 0;
    double coveragePercent = 0.0;
    bool coverageFull = false;
    qint64 coverageDocuments = 0;
    QString timingSummary;
    QVector<VespaHit> hits;
    bool truncated = false;
    QByteArray rawJson;
    QString error;
};

struct VespaDocumentResult {
    bool ok = false;
    bool found = false;
    QString id;
    QString pathId;
    QVariantMap fields;
    QByteArray rawJson;
    QString error;
};

// Pure helpers & URL builders
QString buildVespaBaseUrl(const ConnectionProfile &profile);
QString buildVespaHealthUrl(const ConnectionProfile &profile);
QString buildVespaApplicationStatusUrl(const ConnectionProfile &profile);
QString buildVespaSearchUrl(const ConnectionProfile &profile,
                            const QString &yql,
                            int hits = kVespaDefaultHits,
                            const QString &ranking = {});
QString buildVespaDocumentUrl(const ConnectionProfile &profile,
                              const QString &namespaceName,
                              const QString &docType,
                              const QString &docId);

QByteArray buildVespaAuthHeader(const ConnectionProfile &profile);
QString redactVespaSecret(QString text, const QString &secret);
QString redactVespaProfileSecrets(QString text, const ConnectionProfile &profile);
QByteArray formatVespaJson(const QByteArray &rawJson);

// Pure JSON parsers
VespaHealthInfo parseVespaHealthJson(const QByteArray &json, QString *errorOut = nullptr);
VespaApplicationStatus parseVespaApplicationStatusJson(const QByteArray &json,
                                                       QString *errorOut = nullptr);
VespaSearchResult parseVespaSearchJson(const QByteArray &json, QString *errorOut = nullptr);
VespaDocumentResult parseVespaDocumentJson(const QByteArray &json, QString *errorOut = nullptr);

// Runtime operations (call off GUI thread; credentials remain in memory only)
bool testVespaConnection(const ConnectionProfile &profile,
                         QString *summaryOut = nullptr,
                         QString *errorOut = nullptr,
                         int timeoutMs = kVespaDefaultTimeoutMs);
VespaHealthInfo fetchVespaHealth(const ConnectionProfile &profile,
                                 int timeoutMs = kVespaDefaultTimeoutMs);
VespaApplicationStatus fetchVespaApplicationStatus(const ConnectionProfile &profile,
                                                   int timeoutMs = kVespaDefaultTimeoutMs);
VespaSearchResult executeVespaSearch(const ConnectionProfile &profile,
                                     const QString &yql,
                                     int hits = kVespaDefaultHits,
                                     const QString &ranking = {},
                                     int timeoutMs = kVespaDefaultTimeoutMs);
VespaDocumentResult fetchVespaDocument(const ConnectionProfile &profile,
                                       const QString &namespaceName,
                                       const QString &docType,
                                       const QString &docId,
                                       int timeoutMs = kVespaDefaultTimeoutMs);

} // namespace quesail

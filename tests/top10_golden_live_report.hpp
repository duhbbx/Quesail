// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QVector>
#include <optional>

namespace quesail::test::golden {

struct GoldenEngineSpec {
    int rank;
    DatabaseKind kind;
    const char* name;
    const char* kindKey;
    const char* envPrefix;
    const char* legacyEnvPrefix;
    const char* tier;
    int defaultPort;
    int composePort;
    const char* defaultUser;
    const char* defaultDatabase;
    const char* defaultSchema;
    bool isRedis;
    bool supportsTableAlter;
    bool supportsSchemaCreate;
    bool supportsExportCsv;
    bool supportsGenerateData;
    bool supportsCompareSync;
};

struct JourneyResult {
    QString key;
    QString status = QStringLiteral("skip"); // pass | fail | skip | na
    qint64 elapsedMs = 0;
    QString detail;

    QJsonObject toJson() const {
        QJsonObject obj;
        obj.insert(QStringLiteral("key"), key);
        obj.insert(QStringLiteral("status"), status);
        obj.insert(QStringLiteral("elapsedMs"), elapsedMs);
        obj.insert(QStringLiteral("detail"), detail);
        return obj;
    }
};

struct GoldenEngineReport {
    int rank = 0;
    QString engine;
    QString kindKey;
    QString tier;
    QString status = QStringLiteral("skip");
    qint64 elapsedMs = 0;
    QString serverVersion;
    QString detail;
    QVector<JourneyResult> journeys;

    void setJourney(const QString& key, const QString& st, qint64 ms, const QString& note = {}) {
        for (int i = 0; i < int(journeys.size()); ++i) {
            if (journeys[i].key == key) {
                journeys[i].status = st;
                journeys[i].elapsedMs = ms;
                journeys[i].detail = note;
                return;
            }
        }
        JourneyResult r;
        r.key = key;
        r.status = st;
        r.elapsedMs = ms;
        r.detail = note;
        journeys.append(r);
    }

    QString firstFailure() const {
        for (int i = 0; i < int(journeys.size()); ++i) {
            if (journeys.at(i).status == QStringLiteral("fail"))
                return journeys.at(i).key + QStringLiteral(": ") + journeys.at(i).detail;
        }
        return detail;
    }

    QJsonObject toJson() const {
        QJsonObject obj;
        obj.insert(QStringLiteral("rank"), rank);
        obj.insert(QStringLiteral("engine"), engine);
        obj.insert(QStringLiteral("kindKey"), kindKey);
        obj.insert(QStringLiteral("tier"), tier);
        obj.insert(QStringLiteral("status"), status);
        obj.insert(QStringLiteral("elapsedMs"), elapsedMs);
        obj.insert(QStringLiteral("serverVersion"), serverVersion);
        obj.insert(QStringLiteral("detail"), detail);
        QJsonArray arr;
        for (int i = 0; i < int(journeys.size()); ++i)
            arr.append(journeys.at(i).toJson());
        obj.insert(QStringLiteral("journeys"), arr);
        return obj;
    }
};

struct GoldenReportGuard {
    GoldenEngineReport report;
    QElapsedTimer timer;
    QVector<GoldenEngineReport>* sink = nullptr;
    bool finalized = false;

    GoldenReportGuard(const GoldenEngineSpec& spec, QVector<GoldenEngineReport>* target)
        : sink(target) {
        report.rank = spec.rank;
        report.engine = QString::fromLatin1(spec.name);
        report.kindKey = QString::fromLatin1(spec.kindKey);
        report.tier = QString::fromLatin1(spec.tier);
        timer.start();
    }

    void markSkip(const QString& reason) {
        report.status = QStringLiteral("skip");
        report.detail = reason;
        finalize();
    }

    void markPass(const QString& note = {}) {
        report.status = QStringLiteral("pass");
        if (!note.isEmpty())
            report.detail = note;
        finalize();
    }

    void markFail(const QString& reason) {
        report.status = QStringLiteral("fail");
        if (!reason.isEmpty())
            report.detail = reason;
        finalize();
    }

    void finalize() {
        if (finalized)
            return;
        finalized = true;
        report.elapsedMs = timer.elapsed();
        if (sink)
            sink->append(report);
    }

    ~GoldenReportGuard() {
        if (!finalized)
            finalize();
    }
};

inline QString envWithLegacy(const char* prefix, const char* legacyPrefix,
                               const char* suffix, const QString& fallback = {}) {
    const QByteArray primary = QByteArray(prefix) + suffix;
    if (qEnvironmentVariableIsSet(primary.constData()))
        return qEnvironmentVariable(primary.constData());
    if (legacyPrefix) {
        const QByteArray legacy = QByteArray(legacyPrefix) + suffix;
        if (qEnvironmentVariableIsSet(legacy.constData()))
            return qEnvironmentVariable(legacy.constData());
    }
    return fallback;
}

inline std::optional<int> parseValidPort(const QByteArray& varName) {
    if (!qEnvironmentVariableIsSet(varName.constData()))
        return std::nullopt;
    bool ok = false;
    const int port = qEnvironmentVariableIntValue(varName.constData(), &ok);
    if (!ok || port <= 0 || port > 65535)
        return std::nullopt;
    return port;
}

inline bool isEngineExplicitlySkipped(const GoldenEngineSpec& spec) {
    if (spec.kind == DatabaseKind::SQLite)
        return false;
    const QString raw = qEnvironmentVariable("QUESAIL_LIVE_SKIP_ENGINES");
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QSet<QString> tokens;
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString t = parts.at(i).trimmed().toLower();
        if (!t.isEmpty())
            tokens.insert(t);
    }
    return tokens.contains(QString::fromLatin1(spec.name).toLower()) ||
           tokens.contains(QString::fromLatin1(spec.kindKey).toLower());
}

inline std::optional<ConnectionProfile> loadGoldenLiveProfile(const GoldenEngineSpec& spec,
                                                              const QString& dbOverride = {}) {
    std::optional<int> portOpt = parseValidPort(QByteArray(spec.envPrefix) + "_PORT");
    const char* activePrefix = spec.envPrefix;
    if (!portOpt.has_value() && spec.legacyEnvPrefix) {
        portOpt = parseValidPort(QByteArray(spec.legacyEnvPrefix) + "_PORT");
        if (portOpt.has_value())
            activePrefix = spec.legacyEnvPrefix;
    }
    if (!portOpt.has_value())
        return std::nullopt;

    ConnectionProfile p;
    p.id = QStringLiteral("g10-%1").arg(QString::fromLatin1(spec.kindKey));
    p.name = QStringLiteral("Golden10 %1").arg(QString::fromLatin1(spec.name));
    p.driver = spec.kind;
    p.host = qEnvironmentVariable((QByteArray(activePrefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    p.port = *portOpt;
    p.user = envWithLegacy(activePrefix, nullptr, "_USER", QString::fromUtf8(spec.defaultUser));
    p.password = envWithLegacy(activePrefix, nullptr, "_PASSWORD");
    p.database = dbOverride.isEmpty()
        ? envWithLegacy(activePrefix, nullptr, "_DB", QString::fromUtf8(spec.defaultDatabase))
        : dbOverride;
    p.jdbcDriverJar = envWithLegacy(activePrefix, nullptr, "_JAR");
    p.tls = qEnvironmentVariableIntValue((QByteArray(activePrefix) + "_TLS").constData()) == 1;
    p.credentialSource = p.password.isEmpty()
        ? CredentialSource::Passwordless
        : CredentialSource::Prompt;
    p.advanced.connectTimeout = 10;
    p.advanced.readTimeout = 30;
    p.advanced.writeTimeout = 25;
    return p;
}

inline void writeGoldenReportJsonIfRequested(const QVector<GoldenEngineReport>& reports) {
    const QString outPath = qEnvironmentVariable("QUESAIL_TOP10_GOLDEN_REPORT_JSON");
    if (outPath.trimmed().isEmpty())
        return;
    const QFileInfo fi(outPath);
    QDir().mkpath(fi.absolutePath());
    QJsonArray arr;
    for (int i = 0; i < int(reports.size()); ++i)
        arr.append(reports.at(i).toJson());
    QJsonObject root;
    root.insert(QStringLiteral("suite"), QStringLiteral("quesail-top10-golden-live"));
    root.insert(QStringLiteral("engines"), arr);
    QFile file(outPath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        file.close();
    }
}

} // namespace quesail::test::golden

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

constexpr qint64 kObsOpsMaxResponseBytes = 8 * 1024 * 1024;
constexpr int kObsOpsDefaultTimeoutMs = 15000;
constexpr int kObsOpsMaxListItems = 1000;
constexpr int kObsOpsMaxTopFunctions = 500;

struct AlertmanagerAlert {
    QString fingerprint;
    QString alertName;
    QString severity;
    QString state;
    QString instance;
    QString summary;
    QString startsAt;
    QString endsAt;
    QString generatorUrl;
    QString rawJson;
};

struct AlertmanagerSilenceMatcher {
    QString name;
    QString value;
    bool isRegex = false;
    bool isEqual = true;
};

struct AlertmanagerSilence {
    QString id;
    QString state;
    QString createdBy;
    QString comment;
    QString matchersSummary;
    QString startsAt;
    QString endsAt;
    QString rawJson;
};

struct GrafanaSearchItem {
    QString uid;
    QString title;
    QString type;
    QString folderTitle;
    QString url;
    QString tagsSummary;
    QString rawJson;
};

struct GrafanaDataSource {
    qint64 id = 0;
    QString uid;
    QString name;
    QString type;
    QString url;
    bool isDefault = false;
    QString access;
    QString rawJson;
};

struct GrafanaAlertRule {
    QString uid;
    QString title;
    QString folderUid;
    QString ruleGroup;
    QString condition;
    QString execErrState;
    QString noDataState;
    QString duration;
    QString rawJson;
};

struct SentryProject {
    QString id;
    QString orgSlug;
    QString slug;
    QString name;
    QString platform;
    QString status;
    QString rawJson;
};

struct SentryIssue {
    QString id;
    QString shortId;
    QString title;
    QString culprit;
    QString level;
    QString status;
    QString count;
    qint64 userCount = 0;
    QString lastSeen;
    QString firstSeen;
    QString projectSlug;
    QString rawJson;
};

struct SentryEvent {
    QString id;
    QString eventId;
    QString title;
    QString message;
    QString platform;
    QString environment;
    QString dateCreated;
    QString rawJson;
};

struct PyroscopeApp {
    QString name;
    QString spyName;
    QString sampleRate;
    QString units;
    QString rawJson;
};

struct PyroscopeTopFunction {
    QString functionName;
    qint64 selfSamples = 0;
    qint64 totalSamples = 0;
    double selfPercent = 0.0;
    double totalPercent = 0.0;
};

struct PyroscopeFlamebearerResult {
    qint64 numTicks = 0;
    QString units;
    QString name;
    QVector<PyroscopeTopFunction> topFunctions;
    QString rawJson;
};

// Pure URL & protocol helpers
QString buildObsOpsBaseUrl(const ConnectionProfile &profile);
QString redactObsOpsSecret(QString text, const QString &user, const QString &password);

// Pure Alertmanager parsers / builders
QString parseAlertmanagerStatusVersion(const QByteArray &json, QString *errorOut = nullptr);
QVector<AlertmanagerAlert> parseAlertmanagerAlertsJson(const QByteArray &json,
                                                       QString *errorOut = nullptr);
QVector<AlertmanagerSilence> parseAlertmanagerSilencesJson(const QByteArray &json,
                                                           QString *errorOut = nullptr);
QByteArray buildAlertmanagerSilencePayload(const QVector<AlertmanagerSilenceMatcher> &matchers,
                                           const QString &createdBy,
                                           const QString &comment,
                                           int durationMinutes,
                                           const QDateTime &nowUtc = QDateTime());
QString parseAlertmanagerSilenceCreatedId(const QByteArray &json, QString *errorOut = nullptr);

// Pure Grafana parsers
QString parseGrafanaHealthJson(const QByteArray &json, QString *errorOut = nullptr);
QVector<GrafanaSearchItem> parseGrafanaSearchJson(const QByteArray &json,
                                                  QString *errorOut = nullptr);
QVector<GrafanaDataSource> parseGrafanaDataSourcesJson(const QByteArray &json,
                                                       QString *errorOut = nullptr);
QVector<GrafanaAlertRule> parseGrafanaAlertRulesJson(const QByteArray &json,
                                                     QString *errorOut = nullptr);

// Pure Sentry (GlitchTip compatible) parsers
QVector<SentryProject> parseSentryProjectsJson(const QByteArray &json,
                                               QString *errorOut = nullptr);
QVector<SentryIssue> parseSentryIssuesJson(const QByteArray &json,
                                           QString *errorOut = nullptr);
QVector<SentryEvent> parseSentryEventsJson(const QByteArray &json,
                                           QString *errorOut = nullptr);

// Pure Pyroscope parsers
QVector<PyroscopeApp> parsePyroscopeAppsJson(const QByteArray &json,
                                             QString *errorOut = nullptr);
QVector<PyroscopeApp> parsePyroscopeLabelValuesJson(const QByteArray &json,
                                                    QString *errorOut = nullptr);
PyroscopeFlamebearerResult parsePyroscopeFlamebearerJson(const QByteArray &json,
                                                         QString *errorOut = nullptr);

// Runtime operations (call off GUI thread; credentials come from profile in memory only)
bool testObsOpsConnection(const ConnectionProfile &profile,
                          QString *summaryOut = nullptr,
                          QString *errorOut = nullptr,
                          int timeoutMs = kObsOpsDefaultTimeoutMs);

// Alertmanager runtime operations
QVector<AlertmanagerAlert> fetchAlertmanagerAlerts(const ConnectionProfile &profile,
                                                   QString *errorOut = nullptr,
                                                   int timeoutMs = kObsOpsDefaultTimeoutMs);
QVector<AlertmanagerSilence> fetchAlertmanagerSilences(const ConnectionProfile &profile,
                                                       QString *errorOut = nullptr,
                                                       int timeoutMs = kObsOpsDefaultTimeoutMs);
QString createAlertmanagerSilence(const ConnectionProfile &profile,
                                  const QVector<AlertmanagerSilenceMatcher> &matchers,
                                  const QString &createdBy,
                                  const QString &comment,
                                  int durationMinutes,
                                  QString *errorOut = nullptr,
                                  int timeoutMs = kObsOpsDefaultTimeoutMs);
bool expireAlertmanagerSilence(const ConnectionProfile &profile,
                               const QString &silenceId,
                               QString *errorOut = nullptr,
                               int timeoutMs = kObsOpsDefaultTimeoutMs);

// Grafana runtime operations
QVector<GrafanaSearchItem> fetchGrafanaSearch(const ConnectionProfile &profile,
                                              const QString &query = {},
                                              QString *errorOut = nullptr,
                                              int timeoutMs = kObsOpsDefaultTimeoutMs);
QVector<GrafanaDataSource> fetchGrafanaDataSources(const ConnectionProfile &profile,
                                                   QString *errorOut = nullptr,
                                                   int timeoutMs = kObsOpsDefaultTimeoutMs);
QVector<GrafanaAlertRule> fetchGrafanaAlertRules(const ConnectionProfile &profile,
                                                 QString *errorOut = nullptr,
                                                 int timeoutMs = kObsOpsDefaultTimeoutMs);
QByteArray fetchGrafanaDashboardJson(const ConnectionProfile &profile,
                                     const QString &uid,
                                     QString *errorOut = nullptr,
                                     int timeoutMs = kObsOpsDefaultTimeoutMs);

// Sentry (GlitchTip compatible) runtime operations
QVector<SentryProject> fetchSentryProjects(const ConnectionProfile &profile,
                                           QString *errorOut = nullptr,
                                           int timeoutMs = kObsOpsDefaultTimeoutMs);
QVector<SentryIssue> fetchSentryIssues(const ConnectionProfile &profile,
                                       const QString &orgSlug,
                                       const QString &projectSlug,
                                       const QString &query = {},
                                       QString *errorOut = nullptr,
                                       int timeoutMs = kObsOpsDefaultTimeoutMs);
QVector<SentryEvent> fetchSentryEvents(const ConnectionProfile &profile,
                                       const QString &issueId,
                                       QString *errorOut = nullptr,
                                       int timeoutMs = kObsOpsDefaultTimeoutMs);
bool updateSentryIssueStatus(const ConnectionProfile &profile,
                             const QString &issueId,
                             const QString &status,
                             QString *errorOut = nullptr,
                             int timeoutMs = kObsOpsDefaultTimeoutMs);

// Pyroscope runtime operations
QVector<PyroscopeApp> fetchPyroscopeApps(const ConnectionProfile &profile,
                                         QString *errorOut = nullptr,
                                         int timeoutMs = kObsOpsDefaultTimeoutMs);
PyroscopeFlamebearerResult fetchPyroscopeRender(const ConnectionProfile &profile,
                                                const QString &query,
                                                const QString &from = QStringLiteral("now-1h"),
                                                const QString &until = QStringLiteral("now"),
                                                QString *errorOut = nullptr,
                                                int timeoutMs = kObsOpsDefaultTimeoutMs);

} // namespace quesail

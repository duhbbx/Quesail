// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

constexpr qint64 kJenkinsMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kJenkinsDefaultTimeoutMs = 15000;
constexpr int kJenkinsMaxJobs = 2000;
constexpr int kJenkinsMaxBuilds = 50;

struct JenkinsJob {
    QString name;
    QString fullName;
    QString url;
    QString color;
    QString className;
    bool isFolder = false;
    bool isBuilding = false;
};

struct JenkinsServerInfo {
    QString mode;
    QString nodeDescription;
    QVector<JenkinsJob> jobs;
    bool truncated = false;
};

struct JenkinsBuild {
    qint64 number = 0;
    QString result;
    qint64 durationMs = 0;
    qint64 timestampMs = 0;
    bool building = false;
    QString url;
};

struct JenkinsConsoleLog {
    bool ok = false;
    QString text;
    bool truncated = false;
    int statusCode = 0;
    QString error;
};

struct JenkinsCrumb {
    bool enabled = false;
    QString crumbRequestField;
    QString crumb;
    QString error;
};

struct JenkinsOpResult {
    bool ok = false;
    QString message;
    QString error;
    int statusCode = 0;
    QString queueUrl;
};

struct JenkinsTestResult {
    bool ok = false;
    QString mode;
    QString nodeDescription;
    int jobCount = 0;
    QString summary;
    QString error;
    int statusCode = 0;
};

/**
 * Builds the normalized HTTP/HTTPS base URL for a Jenkins instance (default port 8080).
 * Preserves an explicit scheme, port, and context path (e.g. /jenkins) without trailing slash.
 */
QString buildJenkinsBaseUrl(const ConnectionProfile &profile);

/**
 * Encodes a Jenkins job name or nested folder path into REST API path segments.
 * Example: "team/backend/api build" -> "/job/team/job/backend/job/api%20build".
 */
QString encodeJenkinsJobPath(const QString &fullName);

/**
 * Returns true if the Jenkins `_class` represents a folder/organization/multibranch container.
 */
bool isJenkinsFolderClass(const QString &className);

/**
 * Maps a Jenkins job `color` string to a normalized state key
 * ("success", "failure", "unstable", "aborted", "disabled", "notbuilt", "running", "folder", "unknown").
 */
QString jenkinsColorStateKey(const QString &color);

/**
 * Maps a Jenkins job `color` string to a localized display label.
 */
QString jenkinsColorStatusLabel(const QString &color, bool isFolder = false);

/**
 * Redacts in-memory credentials (API token/password, Basic/Bearer tokens, user:password) from text.
 */
QString redactJenkinsSecrets(const QString &text, const ConnectionProfile &profile);

// Pure JSON parsers (bounded to kJenkinsMaxJobs / kJenkinsMaxBuilds).
JenkinsServerInfo parseJenkinsServerInfoJson(const QByteArray &json,
                                             QString *errorOut = nullptr,
                                             bool *truncatedOut = nullptr);
QVector<JenkinsBuild> parseJenkinsBuildsJson(const QByteArray &json,
                                             QString *errorOut = nullptr,
                                             bool *truncatedOut = nullptr);
JenkinsCrumb parseJenkinsCrumbJson(const QByteArray &json,
                                   QString *errorOut = nullptr);

// Runtime HTTP operations (worker-thread safe; 8 MB response cap; credentials stay in memory only).
JenkinsTestResult testJenkinsConnection(const ConnectionProfile &profile,
                                        int timeoutMs = kJenkinsDefaultTimeoutMs);
JenkinsServerInfo fetchJenkinsServerInfo(const ConnectionProfile &profile,
                                         QString *errorOut = nullptr,
                                         int timeoutMs = kJenkinsDefaultTimeoutMs);
QVector<JenkinsBuild> fetchJenkinsJobBuilds(const ConnectionProfile &profile,
                                            const QString &jobFullName,
                                            QString *errorOut = nullptr,
                                            int timeoutMs = kJenkinsDefaultTimeoutMs);
JenkinsConsoleLog fetchJenkinsConsoleText(const ConnectionProfile &profile,
                                          const QString &jobFullName,
                                          qint64 buildNumber,
                                          int timeoutMs = kJenkinsDefaultTimeoutMs);
JenkinsCrumb fetchJenkinsCrumb(const ConnectionProfile &profile,
                               int timeoutMs = kJenkinsDefaultTimeoutMs);
JenkinsOpResult triggerJenkinsBuild(const ConnectionProfile &profile,
                                    const QString &jobFullName,
                                    int timeoutMs = kJenkinsDefaultTimeoutMs);

} // namespace quesail

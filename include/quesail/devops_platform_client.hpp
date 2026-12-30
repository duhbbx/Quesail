// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

constexpr qint64 kDevopsMaxResponseBytes = 8 * 1024 * 1024;
constexpr int kDevopsDefaultTimeoutMs = 15000;
constexpr int kDevopsMaxItems = 2000;

struct ArgoCdApplication {
    QString name;
    QString project;
    QString namespaceName;
    QString server;
    QString repoUrl;
    QString path;
    QString targetRevision;
    QString syncStatus;
    QString healthStatus;
    QString revision;
    QString operationPhase;
    QString message;
    QByteArray rawJson;
};

struct ArgoCdResourceNode {
    QString group;
    QString version;
    QString kind;
    QString namespaceName;
    QString name;
    QString healthStatus;
    QString healthMessage;
    QString parentRefsSummary;
    QString uid;
    QString createdAt;
};

struct ArgoCdActionResult {
    bool ok = false;
    QString syncStatus;
    QString healthStatus;
    QString operationPhase;
    QString message;
    QByteArray rawJson;
    QString error;
};

struct KeycloakRealmInfo {
    QString realm;
    QString displayName;
    bool enabled = true;
};

struct KeycloakClientInfo {
    QString id;
    QString clientId;
    QString name;
    QString protocol;
    bool enabled = true;
    bool publicClient = false;
    QString rootUrl;
    QByteArray rawJson;
};

struct KeycloakUserInfo {
    QString id;
    QString username;
    QString email;
    QString firstName;
    QString lastName;
    bool enabled = true;
    bool emailVerified = false;
    qint64 createdTimestampMs = 0;
    QByteArray rawJson;
};

struct KeycloakRoleInfo {
    QString id;
    QString name;
    QString description;
    bool composite = false;
    bool clientRole = false;
    QByteArray rawJson;
};

struct KeycloakOidcDiscovery {
    bool ok = false;
    QString issuer;
    QString authorizationEndpoint;
    QString tokenEndpoint;
    QString userinfoEndpoint;
    QString jwksUri;
    QString endSessionEndpoint;
    QByteArray rawJson;
    QString error;
};

// Pure helpers & URL builders
QString buildDevopsBaseUrl(const ConnectionProfile &profile);
QString resolveKeycloakRealm(const ConnectionProfile &profile,
                             const QString &realmOverride = {});
QString redactDevopsSecret(QString text, const QString &secret);
QByteArray formatDevopsJson(const QByteArray &rawJson);

QString buildArgoCdVersionUrl(const ConnectionProfile &profile);
QString buildArgoCdApplicationsUrl(const ConnectionProfile &profile);
QString buildArgoCdApplicationRefreshUrl(const ConnectionProfile &profile,
                                         const QString &appName,
                                         bool hardRefresh = true);
QString buildArgoCdApplicationSyncUrl(const ConnectionProfile &profile,
                                      const QString &appName);
QString buildArgoCdResourceTreeUrl(const ConnectionProfile &profile,
                                   const QString &appName);

QString buildKeycloakOidcDiscoveryUrl(const ConnectionProfile &profile,
                                      const QString &realm = {});
QString buildKeycloakTokenUrl(const ConnectionProfile &profile,
                              const QString &authRealm = QStringLiteral("master"));
QString buildKeycloakRealmsUrl(const ConnectionProfile &profile);
QString buildKeycloakClientsUrl(const ConnectionProfile &profile,
                                const QString &realm = {});
QString buildKeycloakUsersUrl(const ConnectionProfile &profile,
                              const QString &realm = {},
                              const QString &search = {},
                              int maxResults = 200);
QString buildKeycloakRolesUrl(const ConnectionProfile &profile,
                              const QString &realm = {});

// Pure JSON parsers
QString parseArgoCdVersionJson(const QByteArray &json,
                               QString *errorOut = nullptr);
ArgoCdApplication parseArgoCdApplicationJson(const QByteArray &json,
                                             QString *errorOut = nullptr);
QVector<ArgoCdApplication> parseArgoCdApplicationsJson(const QByteArray &json,
                                                       bool *truncatedOut = nullptr,
                                                       QString *errorOut = nullptr);
QVector<ArgoCdResourceNode> parseArgoCdResourceTreeJson(const QByteArray &json,
                                                        bool *truncatedOut = nullptr,
                                                        QString *errorOut = nullptr);

QString parseKeycloakAccessTokenJson(const QByteArray &json,
                                     QString *errorOut = nullptr);
KeycloakOidcDiscovery parseKeycloakOidcDiscoveryJson(const QByteArray &json,
                                                     QString *errorOut = nullptr);
QVector<KeycloakRealmInfo> parseKeycloakRealmsJson(const QByteArray &json,
                                                   QString *errorOut = nullptr);
QVector<KeycloakClientInfo> parseKeycloakClientsJson(const QByteArray &json,
                                                     bool *truncatedOut = nullptr,
                                                     QString *errorOut = nullptr);
QVector<KeycloakUserInfo> parseKeycloakUsersJson(const QByteArray &json,
                                                 bool *truncatedOut = nullptr,
                                                 QString *errorOut = nullptr);
QVector<KeycloakRoleInfo> parseKeycloakRolesJson(const QByteArray &json,
                                                 bool *truncatedOut = nullptr,
                                                 QString *errorOut = nullptr);

// Runtime operations (call off GUI thread; tokens/passwords remain in memory only)
bool testDevopsPlatformConnection(const ConnectionProfile &profile,
                                  QString *summaryOut = nullptr,
                                  QString *errorOut = nullptr,
                                  int timeoutMs = kDevopsDefaultTimeoutMs);

// Argo CD runtime operations (Bearer token from profile.password)
QString fetchArgoCdVersion(const ConnectionProfile &profile,
                           QString *errorOut = nullptr,
                           int timeoutMs = kDevopsDefaultTimeoutMs);
QVector<ArgoCdApplication> listArgoCdApplications(const ConnectionProfile &profile,
                                                  bool *truncatedOut = nullptr,
                                                  QString *errorOut = nullptr,
                                                  int timeoutMs = kDevopsDefaultTimeoutMs);
QVector<ArgoCdResourceNode> fetchArgoCdResourceTree(const ConnectionProfile &profile,
                                                    const QString &appName,
                                                    bool *truncatedOut = nullptr,
                                                    QString *errorOut = nullptr,
                                                    int timeoutMs = kDevopsDefaultTimeoutMs);
ArgoCdActionResult refreshArgoCdApplication(const ConnectionProfile &profile,
                                            const QString &appName,
                                            bool hardRefresh = true,
                                            int timeoutMs = kDevopsDefaultTimeoutMs);
ArgoCdActionResult syncArgoCdApplication(const ConnectionProfile &profile,
                                         const QString &appName,
                                         bool prune = false,
                                         bool dryRun = false,
                                         int timeoutMs = kDevopsDefaultTimeoutMs);

// Keycloak runtime operations (Bearer token if user is empty, else password-grant exchange)
QString exchangeKeycloakAccessToken(const ConnectionProfile &profile,
                                    QString *errorOut = nullptr,
                                    int timeoutMs = kDevopsDefaultTimeoutMs);
KeycloakOidcDiscovery fetchKeycloakOidcDiscovery(const ConnectionProfile &profile,
                                                 const QString &realm = {},
                                                 int timeoutMs = kDevopsDefaultTimeoutMs);
QVector<KeycloakRealmInfo> listKeycloakRealms(const ConnectionProfile &profile,
                                              const QString &bearerToken = {},
                                              QString *errorOut = nullptr,
                                              int timeoutMs = kDevopsDefaultTimeoutMs);
QVector<KeycloakClientInfo> listKeycloakClients(const ConnectionProfile &profile,
                                                const QString &realm = {},
                                                const QString &bearerToken = {},
                                                bool *truncatedOut = nullptr,
                                                QString *errorOut = nullptr,
                                                int timeoutMs = kDevopsDefaultTimeoutMs);
QVector<KeycloakUserInfo> listKeycloakUsers(const ConnectionProfile &profile,
                                            const QString &realm = {},
                                            const QString &search = {},
                                            const QString &bearerToken = {},
                                            bool *truncatedOut = nullptr,
                                            QString *errorOut = nullptr,
                                            int timeoutMs = kDevopsDefaultTimeoutMs);
QVector<KeycloakRoleInfo> listKeycloakRoles(const ConnectionProfile &profile,
                                            const QString &realm = {},
                                            const QString &bearerToken = {},
                                            bool *truncatedOut = nullptr,
                                            QString *errorOut = nullptr,
                                            int timeoutMs = kDevopsDefaultTimeoutMs);

} // namespace quesail

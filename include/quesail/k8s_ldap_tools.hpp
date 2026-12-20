// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

/// Maximum stdout bytes buffered from background kubectl / ldapsearch invocations.
inline constexpr qint64 kMaxInfraCommandOutputBytes = 4 * 1024 * 1024;
/// Maximum stderr bytes buffered from background kubectl / ldapsearch invocations.
inline constexpr qint64 kMaxInfraCommandErrorBytes = 256 * 1024;

/// Parsed Kubernetes context entry from a kubeconfig YAML file.
struct KubeContextInfo {
    QString name;
    QString cluster;
    QString user;
    QString defaultNamespace;
    bool isCurrent = false;
};

/// Normalized Kubernetes resource row parsed from `kubectl get ... -o json`.
struct KubeResourceItem {
    QString kind;
    QString name;
    QString ns;
    QString status;
    QString ageOrCreated;
    QString detail;
    QString yamlOrJsonSummary;
};

/// Parses kubeconfig YAML (`current-context` and `contexts[]`) without external YAML libraries.
QVector<KubeContextInfo> parseKubeconfigYaml(const QString &yamlText, QString *currentContextOut = nullptr);

/// Parses `kubectl get ... -o json` output and masks Secret data/stringData values by default.
QVector<KubeResourceItem> parseKubectlResourceListJson(const QByteArray &jsonBytes, const QString &fallbackKind = {});

/// Builds an injection-safe argument vector for `kubectl get ... -o json`.
QStringList buildKubectlArgs(const QString &context, const QString &ns, const QString &resourceKind,
                             const QString &name = {});

/// Builds an injection-safe argument vector for `kubectl logs ... --tail ...`.
QStringList buildKubectlLogsArgs(const QString &context, const QString &ns, const QString &podName,
                                 int tailLines = 200);

/// Non-secret LDAP search connection specification. Passwords are never stored or passed via CLI.
struct LdapConnectionSpec {
    QString url;
    QString baseDn;
    QString bindDn;
    bool startTls = false;
};

/// Parsed LDAP directory entry with ordered multi-valued attributes.
struct LdapEntry {
    QString dn;
    QVector<QPair<QString, QStringList>> attributes;
};

/// Validates and decomposes an `ldap://` or `ldaps://` URL (rejecting embedded userInfo).
bool parseLdapUrl(const QString &url, QString &schemeOut, QString &hostOut, int &portOut, QString &errorOut);

/// Validates RFC 4515 LDAP search filter syntax (balanced parentheses, non-empty assertions).
bool validateLdapFilter(const QString &filter, QString *error = nullptr);

/// Builds an injection-safe argument vector for `ldapsearch` without ever including credentials.
QStringList buildLdapSearchArgs(const LdapConnectionSpec &spec, const QString &filter, int sizeLimit = 200);

/// Parses LDIF text (including folded continuation lines and `::` base64 values), masking secrets by default.
QVector<LdapEntry> parseLdifEntries(const QString &ldifText, bool maskSecrets = true);

struct KubePortForwardSpec {
    QString contextName;
    QString namespaceName;
    QString resourceType = QStringLiteral("svc");
    QString resourceName;
    int localPort = 0;
    int remotePort = 0;
    QString listenAddress = QStringLiteral("127.0.0.1");
};

struct KubePortForwardCommand {
    bool valid = false;
    QString program = QStringLiteral("kubectl");
    QStringList arguments;
    QString displayCommand;
    QString error;
};

KubePortForwardCommand buildKubePortForwardCommand(const KubePortForwardSpec &spec);

} // namespace quesail

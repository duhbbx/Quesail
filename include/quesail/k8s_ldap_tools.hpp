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

/// Options for streaming or container-scoped `kubectl logs`.
struct KubeLogsOptions {
    QString context;
    QString ns;
    QString podName;
    QString container;
    int tailLines = 200;
    bool follow = false;
    bool timestamps = false;
};

/// Builds an injection-safe argument vector for `kubectl logs [-f] [--timestamps] [-c <container>] --tail=N <pod>`.
QStringList buildKubectlLogsArgs(const KubeLogsOptions &options);

/// Builds an injection-safe argument vector for `kubectl get <kind> <name> -o yaml`.
QStringList buildKubectlGetYamlArgs(const QString &context, const QString &ns,
                                    const QString &resourceKind, const QString &name);

/// Builds an injection-safe argument vector for `kubectl apply -f -`.
QStringList buildKubectlApplyArgs(const QString &context, const QString &ns);

/// Builds an injection-safe argument vector for `kubectl scale <kind> <name> --replicas=N`.
QStringList buildKubectlScaleArgs(const QString &context, const QString &ns,
                                  const QString &resourceKind, const QString &name, int replicas);

/// Builds an injection-safe argument vector for `kubectl rollout restart <kind> <name>`.
QStringList buildKubectlRolloutRestartArgs(const QString &context, const QString &ns,
                                           const QString &resourceKind, const QString &name);

/// Builds an injection-safe argument vector for `kubectl delete <kind> <name>`.
QStringList buildKubectlDeleteArgs(const QString &context, const QString &ns,
                                   const QString &resourceKind, const QString &name);

/// Builds an injection-safe argument vector for `kubectl get events -o json [--field-selector ...]`.
QStringList buildKubectlEventsArgs(const QString &context, const QString &ns,
                                   const QString &fieldSelector = {});

/// Builds an injection-safe argument vector for `kubectl exec [-c <container>] <pod> -- sh -c <command>`.
QStringList buildKubectlExecArgs(const QString &context, const QString &ns,
                                 const QString &podName, const QString &container,
                                 const QString &command);

/// Parsed Kubernetes Event entry from `kubectl get events -o json`.
struct K8sEventEntry {
    QString type;
    QString reason;
    QString objectKind;
    QString objectName;
    QString involvedObject;
    int count = 1;
    QString lastTimestamp;
    QString message;
    QString ns;
};

/// Parses `kubectl get events -o json` output supporting both core/v1 and events.k8s.io/v1 shapes.
QVector<K8sEventEntry> parseK8sEventsJson(const QByteArray &jsonBytes);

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

enum class LdapModifyOp {
    Add,
    Replace,
    Delete
};

struct LdapModifyAttribute {
    LdapModifyOp op = LdapModifyOp::Replace;
    QString name;
    QStringList values;
};

struct LdapModifyEntry {
    QString dn;
    QVector<LdapModifyAttribute> changes;
};

/// Builds an RFC 2849 LDIF record suitable for `ldapadd`.
QString buildLdifAdd(const LdapEntry &entry);

/// Builds an RFC 2849 LDIF modify record suitable for `ldapmodify`.
QString buildLdifModify(const LdapModifyEntry &entry);

/// Builds an RFC 2849 LDIF delete record suitable for `ldapmodify` or inspection.
QString buildLdifDelete(const QString &dn);

/// Builds an RFC 2849 LDIF record replacing `userPassword` (caller keeps password in memory only).
QString buildLdapModifyPasswordLdif(const QString &dn, const QString &newPassword);

/// Builds an injection-safe argument vector for `ldapadd` / `ldapmodify` without CLI passwords.
QStringList buildLdapModifyArgs(const LdapConnectionSpec &spec, bool isAdd = false);

/// Builds an injection-safe argument vector for `ldapdelete` without CLI passwords.
QStringList buildLdapDeleteArgs(const LdapConnectionSpec &spec, const QString &dn);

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

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ConfigDiagnostic {
    int line = 0;
    QString severity; // "error" or "warning"
    QString message;
};

struct NginxConfigSummary {
    QStringList servers;
    QStringList upstreams;
    QStringList listens;
    QVector<ConfigDiagnostic> diagnostics;
};

struct SystemdUnitSummary {
    QStringList sections;
    QString description;
    QString execStart;
    QString serviceType;
    QVector<ConfigDiagnostic> diagnostics;
};

struct FrpConfigSummary {
    QString format; // "toml" or "ini"
    QString serverAddr;
    int bindOrServerPort = 0;
    QStringList proxies;
    QVector<ConfigDiagnostic> diagnostics;
};

struct ServerProcessInfo {
    QString user;
    QString pid;
    QString cpu;
    QString mem;
    QString stat;
    QString command;
};

struct SystemdUnitInfo {
    QString unit;
    QString load;
    QString active;
    QString sub;
    QString description;
};

struct DockerContainerInfo {
    QString id;
    QString name;
    QString image;
    QString status;
    QString ports;
};

struct DnsEntryInfo {
    QString source;
    QString directive;
    QString value;
    QString detail;
};

struct FirewallRuleInfo {
    QString backend;
    QString scope;
    QString target;
    QString action;
    QString source;
    QString detail;
};

struct FirewallInspectResult {
    QString backend;
    QString status;
    bool requiresPrivilege = false;
    QString privilegeHint;
    QVector<FirewallRuleInfo> rules;
};

struct PythonEnvInfo {
    QString name;
    QString kind;
    QString version;
    QString path;
    bool active = false;
};

struct PythonPackageInfo {
    QString name;
    QString version;
};

struct PythonInspectResult {
    QVector<PythonEnvInfo> environments;
    QVector<PythonPackageInfo> packages;
};

struct SystemUpdateInfo {
    QString package;
    QString currentVersion;
    QString candidateVersion;
    QString source;
    QString manager;
};

struct SystemUpdatesInspectResult {
    QString distro;
    QString manager;
    bool requiresPrivilege = false;
    QString privilegeHint;
    QVector<SystemUpdateInfo> updates;
};

struct ServerFileSearchEntry {
    QString path;
    QString directory;
    QString fileName;
};

NginxConfigSummary parseNginxConfig(const QString &text);
SystemdUnitSummary parseSystemdUnit(const QString &text);
FrpConfigSummary parseFrpConfig(const QString &text);

QVector<ServerProcessInfo> parsePsAuxOutput(const QString &text);
QVector<SystemdUnitInfo> parseSystemdUnitsOutput(const QString &text);
QVector<DockerContainerInfo> parseDockerPsOutput(const QString &text);
QVector<QPair<QString, QString>> parseResolvConf(const QString &text);

QString serverDnsInspectCommand();
QVector<DnsEntryInfo> parseDnsInspectOutput(const QString &text);

QString serverFirewallInspectCommand();
FirewallInspectResult parseFirewallInspectOutput(const QString &text);

QString serverPythonInspectCommand();
PythonInspectResult parsePythonInspectOutput(const QString &text);

QString serverUpdatesInspectCommand();
SystemUpdatesInspectResult parseSystemUpdatesOutput(const QString &text);

QVector<ServerFileSearchEntry> parseServerFileSearchOutput(const QString &text);

QString posixShellQuote(const QString &arg);
QString serverFileSearchCommand(const QString &rootPath, const QString &nameGlob, const QString &contentPattern = {});
QString systemdActionCommand(const QString &unitName, const QString &action);
QString dockerActionCommand(const QString &containerId, const QString &action);

} // namespace quesail

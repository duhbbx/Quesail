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

NginxConfigSummary parseNginxConfig(const QString &text);
SystemdUnitSummary parseSystemdUnit(const QString &text);
FrpConfigSummary parseFrpConfig(const QString &text);

QVector<ServerProcessInfo> parsePsAuxOutput(const QString &text);
QVector<SystemdUnitInfo> parseSystemdUnitsOutput(const QString &text);
QVector<DockerContainerInfo> parseDockerPsOutput(const QString &text);
QVector<QPair<QString, QString>> parseResolvConf(const QString &text);

QString posixShellQuote(const QString &arg);
QString serverFileSearchCommand(const QString &rootPath, const QString &nameGlob, const QString &contentPattern = {});
QString systemdActionCommand(const QString &unitName, const QString &action);
QString dockerActionCommand(const QString &containerId, const QString &action);

} // namespace quesail

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace quesail {

inline constexpr int pluginHostApiVersion = 1;

enum class PluginExtensionPoint {
    DataSourceDriver,
    CellRenderer,
    ExportFormat,
    WorkspaceTool,
    AiTool,
};

QString pluginExtensionPointKey(PluginExtensionPoint point);
PluginExtensionPoint pluginExtensionPointFromKey(const QString &key);
QString pluginExtensionPointLabel(PluginExtensionPoint point);

struct PluginManifest {
    QString id;
    QString name;
    QString version;
    QString author;
    QString description;
    int apiVersion = pluginHostApiVersion;
    QString executableRelPath;
    QStringList arguments;
    QVector<PluginExtensionPoint> extensionPoints;
    QString packageSha256;
    QString ed25519SignatureHex;
    bool enabled = true;

    bool operator==(const PluginManifest &other) const;
    bool operator!=(const PluginManifest &other) const { return !(*this == other); }
};

struct PluginVerificationResult {
    bool valid = false;
    bool manifestOk = false;
    bool apiCompatible = false;
    bool executablePresent = false;
    bool sha256Matched = false;
    bool signaturePresent = false;
    QString computedSha256;
    QString error;

    bool operator==(const PluginVerificationResult &other) const;
    bool operator!=(const PluginVerificationResult &other) const { return !(*this == other); }
};

struct PluginRpcRequest {
    qint64 id = 1;
    QString method;
    QJsonObject params;

    bool operator==(const PluginRpcRequest &other) const;
    bool operator!=(const PluginRpcRequest &other) const { return !(*this == other); }
};

struct PluginRpcResponse {
    qint64 id = 0;
    bool ok = false;
    QJsonValue result;
    int errorCode = 0;
    QString errorMessage;

    bool operator==(const PluginRpcResponse &other) const;
    bool operator!=(const PluginRpcResponse &other) const { return !(*this == other); }
};

QJsonObject pluginManifestToJson(const PluginManifest &manifest);
PluginManifest parsePluginManifest(const QByteArray &jsonBytes, QString *error = nullptr);
bool isPluginApiCompatible(int apiVersion, int hostApiVersion = pluginHostApiVersion);
PluginVerificationResult verifyPluginPackage(const QString &pluginDir, bool requireSignature = false);

QByteArray encodePluginRpcRequest(const PluginRpcRequest &req);
PluginRpcResponse decodePluginRpcResponse(const QByteArray &jsonBytes, QString *parseError = nullptr);

bool loadInstalledPlugins(const QString &registryJsonPath, QVector<PluginManifest> &out, QString *error = nullptr);
bool saveInstalledPlugins(const QString &registryJsonPath, const QVector<PluginManifest> &plugins, QString *error = nullptr);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::PluginExtensionPoint)
Q_DECLARE_METATYPE(quesail::PluginManifest)
Q_DECLARE_METATYPE(quesail::PluginVerificationResult)
Q_DECLARE_METATYPE(quesail::PluginRpcRequest)
Q_DECLARE_METATYPE(quesail::PluginRpcResponse)

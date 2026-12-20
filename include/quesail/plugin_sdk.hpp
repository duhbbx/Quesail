// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaType>
#include <QProcessEnvironment>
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

struct Ed25519KeyPair {
    QString publicKeyHex;
    QString privateKeyHex;

    bool operator==(const Ed25519KeyPair &other) const;
    bool operator!=(const Ed25519KeyPair &other) const { return !(*this == other); }
};

struct PluginTrustPolicy {
    bool requireCryptographicSignature = true;
    QStringList trustedPublicKeysHex;
    QStringList revokedPluginIds;
    QStringList revokedPublisherKeysHex;

    bool operator==(const PluginTrustPolicy &other) const;
    bool operator!=(const PluginTrustPolicy &other) const { return !(*this == other); }
};

QJsonObject pluginManifestToJson(const PluginManifest &manifest);
PluginManifest parsePluginManifest(const QByteArray &jsonBytes, QString *error = nullptr);
bool isPluginApiCompatible(int apiVersion, int hostApiVersion = pluginHostApiVersion);
PluginVerificationResult verifyPluginPackage(const QString &pluginDir, bool requireSignature = false);

/**
 * @brief Generates a fresh Ed25519 keypair encoded as 32-byte lowercase hex strings.
 */
Ed25519KeyPair generateEd25519KeyPair();

/**
 * @brief Signs message bytes with a 32-byte hex-encoded Ed25519 private key.
 */
QString signEd25519Hex(const QByteArray &message, const QString &privateKeyHex, QString *error = nullptr);

/**
 * @brief Verifies a 64-byte hex-encoded Ed25519 signature using a 32-byte hex public key.
 */
bool verifyEd25519Hex(const QByteArray &message,
                      const QString &signatureHex,
                      const QString &publicKeyHex,
                      QString *error = nullptr);

/**
 * @brief Verifies a plugin package against trust policy (manifest, path containment, SHA-256,
 *        revocation lists, and real Ed25519 cryptographic signature).
 */
PluginVerificationResult verifyPluginPackageWithTrust(const QString &pluginDir,
                                                      const PluginTrustPolicy &policy);

/**
 * @brief Out-of-process sandboxed JSON-RPC 2.0 plugin host using QProcess.
 *        Designed to be invoked off the GUI thread.
 */
class PluginProcessHost {
public:
    static QProcessEnvironment sanitizeEnvironment(const QProcessEnvironment &baseEnv);
    static PluginRpcResponse invokeRpc(const PluginManifest &manifest,
                                       const QString &pluginDir,
                                       const PluginRpcRequest &req,
                                       int timeoutMs = 5000,
                                       qint64 maxResponseBytes = 1024 * 1024);
};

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
Q_DECLARE_METATYPE(quesail::Ed25519KeyPair)
Q_DECLARE_METATYPE(quesail::PluginTrustPolicy)

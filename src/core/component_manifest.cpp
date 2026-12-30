// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/component_manifest.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/plugin_sdk.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QVersionNumber>

#include <array>
#include <atomic>

namespace quesail {
namespace {

constexpr qint64 kMiB = 1024 * 1024;
constexpr qint64 kMaxManifestAssetBytes = 512 * kMiB;
constexpr auto kDefaultManifestUrl =
    "https://github.com/duhbbx/Quesail/releases/download/components-latest/components-manifest.json";
constexpr auto kAllowedReleaseDownloadPrefix =
    "https://github.com/duhbbx/Quesail/releases/download/";

constexpr int kWorkerSlotCount = 7;
std::array<std::atomic<int>, kWorkerSlotCount> g_activeWorkerCounts{};

int workerPackageSlot(DriverPackage package) {
    switch (package) {
    case DriverPackage::MongoWorker: return 0;
    case DriverPackage::CassandraWorker: return 1;
    case DriverPackage::KafkaWorker: return 2;
    case DriverPackage::ZooKeeperWorker: return 3;
    case DriverPackage::DuckDbWorker: return 4;
    case DriverPackage::NebulaWorker: return 5;
    case DriverPackage::ServiceBusWorker: return 6;
    default: return -1;
    }
}

bool isValidSha256Hex(const QString &hex) {
    static const QRegularExpression kHex(QStringLiteral("^[0-9a-fA-F]{64}$"));
    return kHex.match(hex).hasMatch();
}

bool isSafeAssetFileName(const QString &name) {
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String(".."))
        return false;
    return !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\')) &&
           !name.contains(QChar(0));
}

bool isAllowedAssetUrl(const QUrl &url, const QString &expectedFile) {
    if (!url.isValid() || url.scheme() != QLatin1String("https") ||
        url.host() != QLatin1String("github.com") ||
        !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    const QString text = url.toString(QUrl::FullyEncoded);
    const QString prefix = QLatin1String(kAllowedReleaseDownloadPrefix);
    if (!text.startsWith(prefix))
        return false;
    const QString rest = text.mid(int(prefix.size()));
    const int slash = rest.indexOf(QLatin1Char('/'));
    if (slash <= 0 || slash + 1 >= int(rest.size()))
        return false;
    const QString tag = rest.left(slash);
    const QString filePart = rest.mid(slash + 1);
    if (tag.isEmpty() || tag.contains(QLatin1String("..")) || filePart != expectedFile)
        return false;
    return isSafeAssetFileName(expectedFile);
}

QVersionNumber parseNormalizedVersion(QString raw) {
    raw = raw.trimmed();
    if (raw.startsWith(QLatin1Char('v')) || raw.startsWith(QLatin1Char('V')))
        raw = raw.mid(1);
    const int dash = raw.indexOf(QLatin1Char('-'));
    if (dash > 0)
        raw = raw.left(dash);
    return QVersionNumber::fromString(raw);
}

QString pickDisplayVersion(const QString &engineVersion, const QString &workerVersion) {
    const QString engine = engineVersion.trimmed();
    return engine.isEmpty() ? workerVersion.trimmed() : engine;
}

} // namespace

QUrl componentsManifestUrl() {
    const QString overrideUrl = qEnvironmentVariable("QUESAIL_COMPONENTS_MANIFEST_URL").trimmed();
    if (!overrideUrl.isEmpty()) {
        const QUrl parsed(overrideUrl, QUrl::StrictMode);
        if (parsed.isValid() &&
            (parsed.scheme() == QLatin1String("https") || parsed.scheme() == QLatin1String("http")) &&
            !parsed.host().isEmpty()) {
            return parsed;
        }
    }
    return QUrl(QString::fromLatin1(kDefaultManifestUrl));
}

QUrl componentsManifestSignatureUrl() {
    const QUrl base = componentsManifestUrl();
    return QUrl(base.toString(QUrl::FullyEncoded) + QStringLiteral(".sig"));
}

QString trustedComponentsEd25519PublicKeyHex() {
    const QString envKey = qEnvironmentVariable("QUESAIL_COMPONENTS_ED25519_PUBKEY").trimmed();
    if (!envKey.isEmpty())
        return envKey;
#ifdef QUESAIL_COMPONENTS_ED25519_PUBKEY
    return QString::fromLatin1(QUESAIL_COMPONENTS_ED25519_PUBKEY).trimmed();
#else
    return {};
#endif
}

bool verifyComponentManifestSignature(const QByteArray &rawManifest,
                                      const QByteArray &sigBytes,
                                      const QString &publicKeyHex,
                                      QString *errorOut) {
    const QString sigHex = QString::fromLatin1(sigBytes).trimmed();
    if (sigHex.size() != 128) {
        if (errorOut) {
            *errorOut = quesail::trText(
                QStringLiteral("独立组件清单签名格式无效（需要 128 位十六进制 Ed25519 签名）。"));
        }
        return false;
    }
    return verifyEd25519Hex(rawManifest, sigHex, publicKeyHex, errorOut);
}

ComponentManifest parseComponentManifest(const QByteArray &json, QString *errorOut) {
    ComponentManifest out;
    if (errorOut)
        errorOut->clear();
    if (json.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("独立组件清单为空。"));
        return out;
    }
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("独立组件清单 JSON 解析失败。"));
        return out;
    }
    const QJsonObject root = doc.object();
    const int schemaVersion = root.value(QStringLiteral("schemaVersion")).toInt(0);
    if (schemaVersion != 1) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("不支持的独立组件清单架构版本：%1。"))
                            .arg(schemaVersion);
        }
        return out;
    }
    const QJsonValue componentsVal = root.value(QStringLiteral("components"));
    if (!componentsVal.isObject()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("独立组件清单缺少 components 字段。"));
        return out;
    }

    out.schemaVersion = schemaVersion;
    out.publishedAt = root.value(QStringLiteral("publishedAt")).toString().trimmed();
    static const QRegularExpression kProtoKey(QStringLiteral("^p(\\d+)$"));

    const QJsonObject componentsObj = componentsVal.toObject();
    for (auto pkgIt = componentsObj.constBegin(); pkgIt != componentsObj.constEnd(); ++pkgIt) {
        const QString pkgKey = pkgIt.key().trimmed();
        if (pkgKey.isEmpty() || !pkgIt.value().isObject())
            continue;
        const QJsonObject protoMap = pkgIt.value().toObject();
        for (auto protoIt = protoMap.constBegin(); protoIt != protoMap.constEnd(); ++protoIt) {
            const auto match = kProtoKey.match(protoIt.key().trimmed());
            if (!match.hasMatch() || !protoIt.value().isObject())
                continue;
            bool protoOk = false;
            const int protoVer = match.captured(1).toInt(&protoOk);
            if (!protoOk || protoVer < 1)
                continue;

            const QJsonObject slotObj = protoIt.value().toObject();
            const QString workerVer = slotObj.value(QStringLiteral("workerVersion")).toString().trimmed();
            const QString engineVer = slotObj.value(QStringLiteral("engineVersion")).toString().trimmed();
            const QJsonObject assetsObj = slotObj.value(QStringLiteral("assets")).toObject();
            for (auto assetIt = assetsObj.constBegin(); assetIt != assetsObj.constEnd(); ++assetIt) {
                const QString platform = assetIt.key().trimmed();
                if (platform.isEmpty() || !assetIt.value().isObject())
                    continue;
                const QJsonObject item = assetIt.value().toObject();
                const QString file = item.value(QStringLiteral("file")).toString().trimmed();
                const QString urlStr = item.value(QStringLiteral("url")).toString().trimmed();
                const QString shaHex = item.value(QStringLiteral("sha256")).toString().trimmed();
                const qint64 sizeBytes = quesail::jsonInteger(item.value(QStringLiteral("size")), 0);
                const QUrl assetUrl(urlStr, QUrl::StrictMode);
                if (!isAllowedAssetUrl(assetUrl, file) ||
                    !isValidSha256Hex(shaHex) ||
                    sizeBytes <= 0 || sizeBytes > kMaxManifestAssetBytes) {
                    continue;
                }
                ComponentAssetEntry entry;
                entry.packageKey = pkgKey;
                entry.protocolVersion = protoVer;
                entry.platform = platform;
                entry.file = file;
                entry.url = assetUrl;
                entry.sha256 = QByteArray::fromHex(shaHex.toLatin1());
                entry.sizeBytes = sizeBytes;
                entry.workerVersion = workerVer;
                entry.engineVersion = engineVer;
                out.entries.push_back(std::move(entry));
            }
        }
    }
    out.valid = true;
    return out;
}

std::optional<ComponentAssetEntry> selectComponentAsset(const ComponentManifest &manifest,
                                                        DriverPackage package,
                                                        const QString &platform) {
    if (!manifest.valid || (!isWorkerPackage(package) && package != DriverPackage::SqlCipher))
        return std::nullopt;
    const QString key = driverPackageKey(package);
    const QString targetPlatform = platform.isEmpty() ? packagePlatform() : platform;
    if (key.isEmpty() || targetPlatform.isEmpty())
        return std::nullopt;
    const auto spec = workerProtocolSpec(package);

    std::optional<ComponentAssetEntry> best;
    for (int i = 0; i < int(manifest.entries.size()); ++i) {
        const auto &entry = manifest.entries.at(i);
        if (entry.packageKey != key || entry.platform != targetPlatform)
            continue;
        if (entry.protocolVersion < spec.minProtocolVersion ||
            entry.protocolVersion > spec.targetProtocolVersion) {
            continue;
        }
        if (!best || entry.protocolVersion > best->protocolVersion)
            best = entry;
    }
    return best;
}

DriverDownload driverDownloadFromManifest(const ComponentManifest &manifest,
                                          DriverPackage package,
                                          const QString &platform) {
    const auto selected = selectComponentAsset(manifest, package, platform);
    if (!selected)
        return {};
    const auto base = driverDownload(package);
    const qint64 floorBytes = base.maxBytes > 0 ? base.maxBytes : (48 * kMiB);
    const qint64 maxBytes = qMin<qint64>(kMaxManifestAssetBytes, qMax<qint64>(selected->sizeBytes, floorBytes));
    DriverDownload out;
    out.asset = selected->file;
    out.url = selected->url;
    out.sha256 = selected->sha256;
    out.maxBytes = maxBytes;
    out.archive = true;
    return out;
}

bool isWorkerUpdateAvailableFromManifest(DriverPackage package,
                                         const WorkerManifest &installed,
                                         const ComponentManifest &remoteManifest,
                                         QString *remoteVersionLabelOut,
                                         ComponentAssetEntry *selectedOut) {
    const auto selected = selectComponentAsset(remoteManifest, package);
    if (!selected)
        return false;
    if (selectedOut)
        *selectedOut = *selected;
    if (remoteVersionLabelOut)
        *remoteVersionLabelOut = pickDisplayVersion(selected->engineVersion, selected->workerVersion);

    if (installed.protocolVersion > 0 && selected->protocolVersion > installed.protocolVersion)
        return true;

    const QVersionNumber instEng = parseNormalizedVersion(installed.engineVersion);
    const QVersionNumber remEng = parseNormalizedVersion(selected->engineVersion);
    const QVersionNumber instWrk = parseNormalizedVersion(installed.workerVersion);
    const QVersionNumber remWrk = parseNormalizedVersion(selected->workerVersion);

    if (!instEng.isNull() && !remEng.isNull()) {
        const int cmp = QVersionNumber::compare(remEng, instEng);
        if (cmp > 0)
            return true;
        if (cmp < 0)
            return false;
    }
    if (!instWrk.isNull() && !remWrk.isNull()) {
        const int cmp = QVersionNumber::compare(remWrk, instWrk);
        if (cmp > 0)
            return true;
        if (cmp < 0)
            return false;
    }

    const QString instSha = installed.sha256.trimmed().toLower();
    const QString remSha = QString::fromLatin1(selected->sha256.toHex()).toLower();
    if (!instSha.isEmpty() && !remSha.isEmpty() && instSha != remSha)
        return true;

    return false;
}

int activeWorkerProcessCount(DriverPackage package) {
    const int slot = workerPackageSlot(package);
    if (slot < 0)
        return 0;
    const int value = g_activeWorkerCounts[size_t(slot)].load(std::memory_order_relaxed);
    return value > 0 ? value : 0;
}

void recordActiveWorkerProcessDelta(DriverPackage package, int delta) {
    const int slot = workerPackageSlot(package);
    if (slot < 0 || delta == 0)
        return;
    const int updated = g_activeWorkerCounts[size_t(slot)].fetch_add(delta, std::memory_order_relaxed) + delta;
    if (updated < 0)
        g_activeWorkerCounts[size_t(slot)].store(0, std::memory_order_relaxed);
}

} // namespace quesail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "driver_release_resolver.hpp"

#include "quesail/i18n.hpp"
#include "quesail/version.hpp"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QObject>
#include <QThread>
#include <memory>

namespace quesail::ui {
namespace {

constexpr int kMaxMetadataBytes = 1024 * 1024;
constexpr qint64 kManifestCacheTtlMs = 10 * 60 * 1000;
constexpr int kMaxWorkerDrainMs = 2000;
constexpr int kMaxRenameRetries = 6;
constexpr int kRenameBackoffMs = 150;

struct CachedComponentManifest {
    QString mirrorKey;
    qint64 expiresAtMs = 0;
    quesail::ComponentManifest manifest;
};

CachedComponentManifest &manifestCache() {
    static CachedComponentManifest cache;
    return cache;
}

QString normalizeMirrorCacheKey(const DriverMirrorSettings &mirror) {
    return QString::number(int(mirror.source)) + QLatin1Char('|') + mirror.releaseMirrorPrefix.trimmed();
}

bool removeDirectoryQuiet(const QString &dirPath) {
    if (dirPath.isEmpty() || !QFileInfo::exists(dirPath))
        return true;
    return QDir(dirPath).removeRecursively();
}

QString missingReleaseMessage(quesail::DriverPackage package) {
    if (package == quesail::DriverPackage::Redis)
        return quesail::trText(QStringLiteral("此版本没有对应的 Redis 驱动发布。请使用包含原生组件的安装包。"));
    if (package == quesail::DriverPackage::SqlCipher)
        return quesail::trText(QStringLiteral("此版本尚未发布当前平台的 SQLCipher 驱动组件包，可先手动安装 SQLCipher 或在下方指定本地动态库路径。"));
    if (quesail::isWorkerPackage(package))
        return quesail::trText(QStringLiteral("此版本尚未发布独立驱动组件包，可点击「刷新」检测随程序附带的组件或从源码构建。"));
    return quesail::trText(QStringLiteral("此版本的托管 Java 组件尚未发布。可以使用系统 Java 或自定义路径。"));
}

bool isTransportFailure(int httpStatus, QNetworkReply::NetworkError netErr) {
    return netErr != QNetworkReply::NoError && httpStatus == 0;
}

QString transportFailureMessage(const QUrl &failedUrl,
                                QNetworkReply::NetworkError netErr,
                                const QString &errorDetail) {
    const QString host = failedUrl.host().isEmpty() ? QStringLiteral("GitHub") : failedUrl.host();
    if (netErr == QNetworkReply::TimeoutError ||
        netErr == QNetworkReply::ProxyTimeoutError ||
        netErr == QNetworkReply::OperationCanceledError) {
        return quesail::trText(
                   QStringLiteral("连接 %1 超时，请检查网络、代理规则（如 PAC 白名单）或切换下载镜像源。"))
            .arg(host);
    }
    if (netErr == QNetworkReply::HostNotFoundError) {
        return quesail::trText(
                   QStringLiteral("无法解析 %1，请检查 DNS、代理设置或切换下载镜像源。"))
            .arg(host);
    }
    const QString detail = errorDetail.trimmed().isEmpty() ? QString::number(int(netErr)) : errorDetail.trimmed();
    return quesail::trText(
               QStringLiteral("无法连接 %1（%2），请检查网络、代理设置或切换下载镜像源。"))
        .arg(host, detail);
}

QUrl versionedReleaseAssetUrl(const QString &version, const QString &assetName) {
    return QUrl(QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/v%1/%2")
                    .arg(version, assetName));
}

void fetchBounded(
    QObject *context,
    const std::function<QNetworkReply *(const QUrl &)> &sendGet,
    const std::function<bool()> &isStale,
    const std::function<void()> &clearActiveReply,
    const QUrl &url,
    const std::function<void(int httpStatus, QNetworkReply::NetworkError netErr,
                             bool rateLimited, const QUrl &finalUrl,
                             const QString &errorString, const QByteArray &body)> &onDone) {
    QNetworkReply *reply = sendGet(url);
    auto buf = std::make_shared<QByteArray>();
    QObject::connect(reply, &QIODevice::readyRead, context, [reply, buf] {
        buf->append(reply->readAll());
        if (buf->size() > kMaxMetadataBytes)
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, context,
                     [reply, buf, url, isStale, clearActiveReply, onDone] {
        if (isStale()) {
            reply->deleteLater();
            return;
        }
        buf->append(reply->readAll());
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const auto netErr = reply->error();
        const bool rateLimited = (httpStatus == 429) ||
            (httpStatus == 403 && reply->rawHeader("X-RateLimit-Remaining") == "0");
        const QUrl finalUrl = reply->url().isValid() ? reply->url() : url;
        const QString errorString = reply->errorString();
        const QByteArray payload = *buf;
        clearActiveReply();
        reply->deleteLater();
        onDone(httpStatus, netErr, rateLimited, finalUrl, errorString, payload);
    });
}

void fetchComponentManifestWithResult(
    QObject *context,
    const std::function<QNetworkReply *(const QUrl &)> &sendGet,
    const std::function<bool()> &isStale,
    const std::function<void()> &clearActiveReply,
    const DriverMirrorSettings &mirror,
    bool forceRefresh,
    const std::function<void(const quesail::ComponentManifest &manifest,
                             bool transportFailed,
                             const QUrl &failedUrl,
                             QNetworkReply::NetworkError netErr,
                             const QString &errorString)> &onDone) {
    const QString cacheKey = normalizeMirrorCacheKey(mirror);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (!forceRefresh) {
        const auto &cached = manifestCache();
        if (cached.manifest.valid && cached.mirrorKey == cacheKey && nowMs < cached.expiresAtMs) {
            onDone(cached.manifest, false, QUrl{}, QNetworkReply::NoError, QString{});
            return;
        }
    }

    const QUrl manifestUrl = resolveMirrorAssetUrl(quesail::componentsManifestUrl(), mirror);
    fetchBounded(context, sendGet, isStale, clearActiveReply, manifestUrl,
                 [context, sendGet, isStale, clearActiveReply, mirror, cacheKey, onDone](
                     int httpStatus, QNetworkReply::NetworkError netErr,
                     bool /*rateLimited*/, const QUrl &finalUrl,
                     const QString &errorString, const QByteArray &body) {
        if (isTransportFailure(httpStatus, netErr)) {
            onDone(quesail::ComponentManifest{}, true, finalUrl, netErr, errorString);
            return;
        }
        if (netErr != QNetworkReply::NoError || body.isEmpty()) {
            onDone(quesail::ComponentManifest{}, false, finalUrl, netErr, errorString);
            return;
        }
        auto finalize = [cacheKey, onDone](const QByteArray &raw) {
            const auto parsed = quesail::parseComponentManifest(raw);
            if (parsed.valid) {
                auto &cache = manifestCache();
                cache.mirrorKey = cacheKey;
                cache.expiresAtMs = QDateTime::currentMSecsSinceEpoch() + kManifestCacheTtlMs;
                cache.manifest = parsed;
            }
            onDone(parsed, false, QUrl{}, QNetworkReply::NoError, QString{});
        };
        const QString pubKey = quesail::trustedComponentsEd25519PublicKeyHex();
        if (pubKey.isEmpty()) {
            finalize(body);
            return;
        }
        const QUrl sigUrl = resolveMirrorAssetUrl(quesail::componentsManifestSignatureUrl(), mirror);
        fetchBounded(context, sendGet, isStale, clearActiveReply, sigUrl,
                     [body, pubKey, finalize, onDone](
                         int sigStatus, QNetworkReply::NetworkError sigErr,
                         bool /*sigRateLimited*/, const QUrl &sigFinalUrl,
                         const QString &sigErrorString, const QByteArray &sigBody) {
            if (isTransportFailure(sigStatus, sigErr)) {
                onDone(quesail::ComponentManifest{}, true, sigFinalUrl, sigErr, sigErrorString);
                return;
            }
            if (sigErr != QNetworkReply::NoError ||
                !quesail::verifyComponentManifestSignature(body, sigBody, pubKey)) {
                onDone(quesail::ComponentManifest{}, false, sigFinalUrl, sigErr, sigErrorString);
                return;
            }
            finalize(body);
        });
    });
}

void finishWithMirror(quesail::DriverDownload asset,
                      const DriverMirrorSettings &mirror,
                      const std::function<void(quesail::DriverDownload)> &onResolved) {
    asset.url = resolveMirrorAssetUrl(asset.url, mirror);
    onResolved(std::move(asset));
}

QString expectedWorkerShortId(quesail::DriverPackage package) {
    const QString key = quesail::driverPackageKey(package);
    return key.endsWith(QLatin1String("-worker")) ? key.left(int(key.size()) - 7) : key;
}

bool isExpectedWorkerKey(quesail::DriverPackage package, const QString &actualKey) {
    const QString trimmed = actualKey.trimmed().toLower();
    if (trimmed.isEmpty())
        return true;
    const QString pkgKey = quesail::driverPackageKey(package).toLower();
    const QString shortId = expectedWorkerShortId(package).toLower();
    return trimmed == pkgKey || trimmed == shortId;
}

} // namespace

void invalidateComponentManifestCache() {
    manifestCache() = CachedComponentManifest{};
}

void fetchComponentManifestAsync(
    QObject *context,
    const std::function<QNetworkReply *(const QUrl &)> &sendGet,
    const std::function<bool()> &isStale,
    const std::function<void()> &clearActiveReply,
    const DriverMirrorSettings &mirror,
    bool forceRefresh,
    const std::function<void(const quesail::ComponentManifest &)> &onDone) {
    fetchComponentManifestWithResult(
        context, sendGet, isStale, clearActiveReply, mirror, forceRefresh,
        [onDone](const quesail::ComponentManifest &manifest,
                 bool /*transportFailed*/,
                 const QUrl & /*failedUrl*/,
                 QNetworkReply::NetworkError /*netErr*/,
                 const QString & /*errorString*/) {
            onDone(manifest);
        });
}

void finalizeWorkerManifestAfterInstall(quesail::DriverPackage package,
                                        const QString &targetDir,
                                        const QString &activatedExe,
                                        const QString &shaHex) {
    auto manifest = quesail::readWorkerManifest(targetDir);
    bool needsWrite = !manifest.valid;
    if (!manifest.valid) {
        manifest = quesail::probeWorkerInfo(activatedExe);
        manifest.packageKey = quesail::driverPackageKey(package);
        manifest.platform = quesail::packagePlatform();
        if (manifest.protocolVersion <= 0)
            manifest.protocolVersion = quesail::workerProtocolSpec(package).targetProtocolVersion;
        if (manifest.workerVersion.isEmpty())
            manifest.workerVersion = quesail::coreVersionString();
    }
    const QString normalizedSha = shaHex.trimmed().toLower();
    if (!normalizedSha.isEmpty() && manifest.sha256.trimmed().toLower() != normalizedSha) {
        manifest.sha256 = normalizedSha;
        needsWrite = true;
    }
    if (needsWrite)
        quesail::writeWorkerManifest(targetDir, manifest);
    quesail::cleanupOutdatedWorkerDirectories(package);
}

QString computeSha256HexFile(const QString &filePath,
                             const std::shared_ptr<std::atomic_bool> &cancelled,
                             bool *okOut) {
    if (okOut)
        *okOut = false;
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    QByteArray buffer;
    buffer.resize(256 * 1024);
    while (!f.atEnd()) {
        if (cancelled && cancelled->load())
            return {};
        const qint64 n = f.read(buffer.data(), buffer.size());
        if (n < 0)
            return {};
        if (n > 0)
            hasher.addData(QByteArray::fromRawData(buffer.constData(), static_cast<int>(n)));
    }
    if (okOut)
        *okOut = true;
    return QString::fromLatin1(hasher.result().toHex()).toLower();
}

bool validateAndStageLocalArchive(const QString &srcPath,
                                  const QString &stagedPath,
                                  const std::shared_ptr<std::atomic_bool> &cancelFlag,
                                  QString *shaHexOut) {
    if (shaHexOut)
        shaHexOut->clear();
    if (!QFile::copy(srcPath, stagedPath))
        return false;
    bool hashOk = false;
    const QString hex = computeSha256HexFile(stagedPath, cancelFlag, &hashOk);
    if (!hashOk || hex.isEmpty())
        return false;
    if (shaHexOut)
        *shaHexOut = hex;
    return true;
}

bool isSupportedLocalWorkerArchive(const QString &filePath) {
    const QFileInfo src(filePath);
    const QString lowerName = src.fileName().toLower();
    const bool validExt = lowerName.endsWith(QLatin1String(".tar.gz")) ||
                          lowerName.endsWith(QLatin1String(".tgz")) ||
                          lowerName.endsWith(QLatin1String(".zip"));
    return src.isFile() && src.isReadable() && validExt &&
           src.size() > 0 && src.size() <= 512LL * 1024 * 1024;
}

QNetworkReply *createDriverNetworkReply(QNetworkAccessManager *network,
                                        const QUrl &url,
                                        int timeoutMs) {
    QNetworkRequest req(url);
    req.setRawHeader("User-Agent", "Quesail-DriverManager");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(timeoutMs);
    QNetworkReply *r = network->get(req);
    r->setReadBufferSize(128 * 1024);
    return r;
}

DriverActivationOutcome activateExtractedComponentDir(
    quesail::DriverPackage activePackage,
    const QString &payloadPath,
    const QString &targetPath,
    const QString &installedRelPath,
    const QString &shaHex,
    quint64 generation,
    const std::shared_ptr<std::atomic_bool> &cancelFlag) {
    DriverActivationOutcome outcome;
    outcome.package = activePackage;
    outcome.sha256Hex = shaHex;

    if (cancelFlag && cancelFlag->load())
        return outcome;

    const bool isJava = (activePackage == quesail::DriverPackage::Java);
    const bool isWorker = quesail::isWorkerPackage(activePackage);

    const QDir root(payloadPath);
    const QString rootCanonical = root.canonicalPath();
    const QFileInfo rawTarget(root.filePath(installedRelPath));
    if ((isWorker || isJava) && rawTarget.isFile()) {
        QFile::setPermissions(rawTarget.absoluteFilePath(),
                              rawTarget.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    }

    const QFileInfo checked(root.filePath(installedRelPath));
    const QString checkedCanonical = checked.canonicalFilePath();
    const bool insideRoot = !rootCanonical.isEmpty() && !checkedCanonical.isEmpty() &&
                            checkedCanonical.startsWith(rootCanonical + QLatin1Char('/'));
    const bool javaReleasePresent = !isJava || QFileInfo(root.filePath(QStringLiteral("release"))).isFile();
    const bool execOk = (!isJava && !isWorker) || checked.isExecutable();

    if (!checked.isFile() || !insideRoot || !javaReleasePresent || !execOk) {
        outcome.ok = false;
        outcome.message = quesail::trText(QStringLiteral("组件解压失败，或组件内容与当前平台不匹配。"));
        return outcome;
    }

    if (isWorker) {
        auto info = quesail::probeWorkerInfo(checked.absoluteFilePath(), 1500);
        const auto fileManifest = quesail::readWorkerManifest(payloadPath);
        if (!info.valid) {
            info = fileManifest;
        } else {
            if (info.packageKey.isEmpty())
                info.packageKey = fileManifest.packageKey;
            if (info.protocolVersion <= 0)
                info.protocolVersion = fileManifest.protocolVersion;
        }
        if (!isExpectedWorkerKey(activePackage, info.packageKey)) {
            outcome.ok = false;
            outcome.message = quesail::trText(QStringLiteral("所选组件包与当前驱动不匹配（识别为 %1）。"))
                                  .arg(info.packageKey);
            return outcome;
        }
        const auto spec = quesail::workerProtocolSpec(activePackage);
        if (info.protocolVersion > 0 &&
            (info.protocolVersion < spec.minProtocolVersion ||
             info.protocolVersion > spec.targetProtocolVersion)) {
            outcome.ok = false;
            outcome.message = quesail::trText(QStringLiteral("组件协议版本不兼容（包内 v%1，当前主程序支持 v%2~v%3）。"))
                                  .arg(info.protocolVersion)
                                  .arg(spec.minProtocolVersion)
                                  .arg(spec.targetProtocolVersion);
            return outcome;
        }

        const QDeadlineTimer drainDeadline(kMaxWorkerDrainMs);
        while (quesail::activeWorkerProcessCount(activePackage) > 0 && !drainDeadline.hasExpired()) {
            if (cancelFlag && cancelFlag->load())
                return outcome;
            QThread::msleep(50);
        }
    }

    if (!QDir().mkpath(QFileInfo(targetPath).absolutePath())) {
        outcome.ok = false;
        outcome.message = quesail::trText(QStringLiteral("无法安装组件，请检查目录权限。"));
        return outcome;
    }

    const QString backupPath = targetPath + QStringLiteral(".bak-") + QString::number(generation);
    bool movedExisting = false;
    if (QFileInfo::exists(targetPath)) {
        removeDirectoryQuiet(backupPath);
        for (int attempt = 0; attempt < kMaxRenameRetries; ++attempt) {
            if (cancelFlag && cancelFlag->load())
                return outcome;
            if (QDir().rename(targetPath, backupPath)) {
                movedExisting = true;
                break;
            }
            if (attempt + 1 < kMaxRenameRetries)
                QThread::msleep(kRenameBackoffMs);
        }
        if (!movedExisting) {
            outcome.ok = false;
            outcome.message = quesail::trText(QStringLiteral("无法替换旧版本组件目录，请断开相关连接或检查文件占用与权限。"));
            return outcome;
        }
    }

    if (!QDir().rename(root.absolutePath(), targetPath)) {
        if (movedExisting)
            QDir().rename(backupPath, targetPath);
        outcome.ok = false;
        outcome.message = quesail::trText(QStringLiteral("无法安装组件，请检查目录权限。"));
        return outcome;
    }

    if (movedExisting)
        removeDirectoryQuiet(backupPath);
    const QString activatedExe = QDir(targetPath).filePath(installedRelPath);
    outcome.ok = QFileInfo(activatedExe).isFile();
    outcome.activatedPath = activatedExe;
    if (isWorker && outcome.ok)
        finalizeWorkerManifestAfterInstall(activePackage, targetPath, activatedExe, shaHex);
    outcome.message = isJava
        ? quesail::trText(QStringLiteral("Java 运行时已校验并激活。"))
        : (activePackage == quesail::DriverPackage::SqlCipher
               ? quesail::trText(QStringLiteral("SQLCipher 加密驱动已校验并激活。"))
               : (isWorker
                      ? quesail::trText(QStringLiteral("独立驱动组件已校验并激活，可返回连接测试。"))
                      : quesail::trText(QStringLiteral("Redis 原生驱动已校验并激活。"))));
    return outcome;
}

void resolveDriverReleaseAsset(
    QObject *context,
    const std::function<QNetworkReply *(const QUrl &)> &sendGet,
    const std::function<bool()> &isStale,
    const std::function<void()> &clearActiveReply,
    quesail::DriverPackage package,
    quesail::DriverDownload download,
    const DriverMirrorSettings &mirror,
    const std::function<void(quesail::DriverDownload)> &onResolved,
    const std::function<void(const QString &errorMessage)> &onFailed,
    const std::function<void(const QString &statusMessage)> &onProgress,
    const QString &releaseVersionOverride) {
    const QString trimmedOverride = releaseVersionOverride.trimmed();
    const bool hasOverride = !trimmedOverride.isEmpty();
    const QString effectiveVersion = hasOverride ? trimmedOverride : quesail::versionString();
    const bool isDevBuild = effectiveVersion.contains(QStringLiteral("-dev"), Qt::CaseInsensitive);
    auto reportProgress = [onProgress](const QString &msg) {
        if (onProgress)
            onProgress(msg);
    };

    // Step C: GitHub Releases API fallback (for older releases lacking .sha256 sidecars).
    auto tryGithubApi = [context, sendGet, isStale, clearActiveReply,
                         package, download, mirror, onResolved, onFailed,
                         reportProgress, effectiveVersion](bool prevSaw404) {
        const QUrl apiUrl(QStringLiteral("https://api.github.com/repos/duhbbx/Quesail/releases/tags/v") +
                          effectiveVersion);
        reportProgress(quesail::trText(QStringLiteral("正在查询 Release 元数据（%1）…")).arg(apiUrl.host()));
        fetchBounded(context, sendGet, isStale, clearActiveReply, apiUrl,
                     [package, download, mirror, onResolved, onFailed, prevSaw404](
                         int httpStatus, QNetworkReply::NetworkError netErr,
                         bool rateLimited, const QUrl &finalUrl,
                         const QString &errorString, const QByteArray &body) {
            if (isTransportFailure(httpStatus, netErr)) {
                onFailed(transportFailureMessage(finalUrl, netErr, errorString));
                return;
            }
            if (netErr != QNetworkReply::NoError) {
                if (httpStatus == 404 || (rateLimited && prevSaw404)) {
                    onFailed(missingReleaseMessage(package));
                } else if (rateLimited) {
                    onFailed(quesail::trText(QStringLiteral("GitHub 暂时限制了组件下载请求。请稍后再试或切换镜像源。")));
                } else {
                    onFailed(quesail::trText(QStringLiteral("无法读取此版本的 GitHub Release。请检查网络后重试。")));
                }
                return;
            }
            auto asset = quesail::githubDriverAsset(download, body);
            if (asset.url.isEmpty()) {
                onFailed(quesail::trText(QStringLiteral("此版本尚未发布与当前平台匹配的组件。")));
                return;
            }
            finishWithMirror(std::move(asset), mirror, onResolved);
        });
    };

    // Step B: SHA256SUMS.txt direct release asset (bypasses api.github.com rate limit).
    auto trySumsFile = [context, sendGet, isStale, clearActiveReply,
                        download, mirror, onResolved, onFailed, tryGithubApi,
                        reportProgress, hasOverride, effectiveVersion](bool sidecar404) {
        const QUrl officialSumsUrl = hasOverride
            ? versionedReleaseAssetUrl(effectiveVersion, QStringLiteral("SHA256SUMS.txt"))
            : quesail::releaseSha256SumsUrl();
        const QUrl sumsUrl = resolveMirrorAssetUrl(officialSumsUrl, mirror);
        reportProgress(quesail::trText(QStringLiteral("正在读取校验汇总文件（%1）…")).arg(sumsUrl.host()));
        fetchBounded(context, sendGet, isStale, clearActiveReply, sumsUrl,
                     [download, mirror, onResolved, onFailed, tryGithubApi,
                      sidecar404, hasOverride, effectiveVersion](
                         int httpStatus, QNetworkReply::NetworkError netErr,
                         bool /*rateLimited*/, const QUrl &finalUrl,
                         const QString &errorString, const QByteArray &body) {
            if (isTransportFailure(httpStatus, netErr)) {
                onFailed(transportFailureMessage(finalUrl, netErr, errorString));
                return;
            }
            if (netErr == QNetworkReply::NoError) {
                auto asset = quesail::driverAssetFromSha256Text(download, body);
                if (!asset.url.isEmpty()) {
                    if (hasOverride)
                        asset.url = versionedReleaseAssetUrl(effectiveVersion, asset.asset);
                    finishWithMirror(std::move(asset), mirror, onResolved);
                    return;
                }
            }
            tryGithubApi(sidecar404 && httpStatus == 404);
        });
    };

    // Step A: <asset>.sha256 sidecar direct download (single small request, zero API quota).
    auto trySidecar = [context, sendGet, isStale, clearActiveReply,
                       download, mirror, onResolved, onFailed, trySumsFile,
                       reportProgress, hasOverride, effectiveVersion]() {
        const QUrl officialSidecarUrl = hasOverride
            ? versionedReleaseAssetUrl(effectiveVersion, download.asset + QStringLiteral(".sha256"))
            : quesail::releaseAssetSha256Url(download.asset);
        const QUrl sidecarUrl = resolveMirrorAssetUrl(officialSidecarUrl, mirror);
        reportProgress(quesail::trText(QStringLiteral("正在读取官方校验文件（%1）…")).arg(sidecarUrl.host()));
        fetchBounded(context, sendGet, isStale, clearActiveReply, sidecarUrl,
                     [download, mirror, onResolved, onFailed, trySumsFile,
                      hasOverride, effectiveVersion](
                         int httpStatus, QNetworkReply::NetworkError netErr,
                         bool /*rateLimited*/, const QUrl &finalUrl,
                         const QString &errorString, const QByteArray &body) {
            if (isTransportFailure(httpStatus, netErr)) {
                onFailed(transportFailureMessage(finalUrl, netErr, errorString));
                return;
            }
            if (netErr == QNetworkReply::NoError) {
                auto asset = quesail::driverAssetFromSha256Text(download, body);
                if (!asset.url.isEmpty()) {
                    if (hasOverride)
                        asset.url = versionedReleaseAssetUrl(effectiveVersion, asset.asset);
                    finishWithMirror(std::move(asset), mirror, onResolved);
                    return;
                }
            }
            trySumsFile(httpStatus == 404);
        });
    };

    // Step 0: Decoupled components-manifest.json lookup for independent worker/native packages.
    if (quesail::isWorkerPackage(package) || package == quesail::DriverPackage::SqlCipher) {
        const QUrl manifestUrl = resolveMirrorAssetUrl(quesail::componentsManifestUrl(), mirror);
        reportProgress(quesail::trText(QStringLiteral("正在读取组件清单（%1）…")).arg(manifestUrl.host()));
        fetchComponentManifestWithResult(
            context, sendGet, isStale, clearActiveReply, mirror, false,
            [package, mirror, onResolved, onFailed, trySidecar, isDevBuild](
                const quesail::ComponentManifest &manifest,
                bool transportFailed,
                const QUrl &failedUrl,
                QNetworkReply::NetworkError netErr,
                const QString &errorString) {
                if (transportFailed) {
                    onFailed(transportFailureMessage(failedUrl, netErr, errorString));
                    return;
                }
                auto asset = quesail::driverDownloadFromManifest(manifest, package);
                if (!asset.url.isEmpty()) {
                    finishWithMirror(std::move(asset), mirror, onResolved);
                    return;
                }
                if (isDevBuild) {
                    onFailed(missingReleaseMessage(package));
                    return;
                }
                trySidecar();
            });
        return;
    }
    if (isDevBuild) {
        onFailed(missingReleaseMessage(package));
        return;
    }
    trySidecar();
}

} // namespace quesail::ui

#include "quesail/auto_updater.hpp"
#include "quesail/i18n.hpp"
#include "quesail/plugin_sdk.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QCoreApplication>
#include <QSysInfo>
#include <algorithm>
#include <tuple>
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
#include <gnu/libc-version.h>
#endif

namespace quesail {
namespace {

constexpr qint64 kMaxManifestBytes = 8 * 1024 * 1024;
constexpr qint64 kHashChunkBytes = 64 * 1024;

struct ParsedSemVer {
    QVector<qulonglong> core;
    QStringList preRelease;
    bool valid = false;
};

ParsedSemVer parseSemVer(const QString &input) {
    ParsedSemVer out;
    QString s = input.trimmed();
    if (s.startsWith(QLatin1Char('v')) || s.startsWith(QLatin1Char('V')))
        s.remove(0, 1);
    const int plusIdx = s.indexOf(QLatin1Char('+'));
    if (plusIdx >= 0)
        s = s.left(plusIdx);
    if (s.isEmpty())
        return out;

    const int dashIdx = s.indexOf(QLatin1Char('-'));
    const QString coreStr = dashIdx >= 0 ? s.left(dashIdx) : s;
    const QString preStr = dashIdx >= 0 ? s.mid(dashIdx + 1) : QString();

    const QStringList coreParts = coreStr.split(QLatin1Char('.'), Qt::KeepEmptyParts);
    if (coreParts.isEmpty())
        return out;
    for (const QString &part : coreParts) {
        bool ok = false;
        const qulonglong val = part.toULongLong(&ok);
        if (!ok)
            return ParsedSemVer{};
        out.core.append(val);
    }
    while (out.core.size() < 3)
        out.core.append(0);

    if (dashIdx >= 0 && !preStr.isEmpty())
        out.preRelease = preStr.split(QLatin1Char('.'), Qt::KeepEmptyParts);
    out.valid = true;
    return out;
}

bool isAllDigits(const QString &s) {
    if (s.isEmpty())
        return false;
    for (const QChar c : s) {
        if (c < QLatin1Char('0') || c > QLatin1Char('9'))
            return false;
    }
    return true;
}

int comparePreReleaseIdentifier(const QString &a, const QString &b) {
    const bool aNum = isAllDigits(a);
    const bool bNum = isAllDigits(b);
    if (aNum && bNum) {
        bool okA = false;
        bool okB = false;
        const qulonglong va = a.toULongLong(&okA);
        const qulonglong vb = b.toULongLong(&okB);
        if (okA && okB) {
            if (va < vb)
                return -1;
            if (va > vb)
                return 1;
            return 0;
        }
    }
    if (aNum != bNum)
        return aNum ? -1 : 1; // Numeric identifiers have lower precedence than non-numeric.
    const int cmp = QString::compare(a, b, Qt::CaseSensitive);
    if (cmp < 0)
        return -1;
    if (cmp > 0)
        return 1;
    return 0;
}

QString normalizePlatformKey(const QString &platform) {
    const QString p = platform.trimmed().toLower();
    if (p == QLatin1String("darwin") || p == QLatin1String("osx") || p == QLatin1String("mac"))
        return QStringLiteral("macos");
    if (p == QLatin1String("win") || p == QLatin1String("win32") || p == QLatin1String("win64"))
        return QStringLiteral("windows");
    if (p == QLatin1String("uniontech") || p == QLatin1String("deepin"))
        return QStringLiteral("uos");
    if (p == QLatin1String("kylinos") || p == QLatin1String("neokylin"))
        return QStringLiteral("kylin");
    if (p == QLatin1String("ohos") || p == QLatin1String("harmony"))
        return QStringLiteral("harmonyos");
    return p;
}

QString normalizeArchKey(const QString &arch) {
    const QString a = arch.trimmed().toLower();
    if (a == QLatin1String("aarch64"))
        return QStringLiteral("arm64");
    if (a == QLatin1String("amd64") || a == QLatin1String("x64"))
        return QStringLiteral("x86_64");
    return a;
}

bool isValidSha256Hex(const QString &hex) {
    static const QRegularExpression kSha256Regex(QStringLiteral("\\A[0-9a-fA-F]{64}\\z"));
    return kSha256Regex.match(hex).hasMatch();
}

bool isValidSignatureHexFormat(const QString &hex) {
    if (hex.size() < 64 || (hex.size() % 2) != 0)
        return false;
    for (const QChar c : hex) {
        const bool isHex = (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
                           (c >= QLatin1Char('a') && c <= QLatin1Char('f')) ||
                           (c >= QLatin1Char('A') && c <= QLatin1Char('F'));
        if (!isHex)
            return false;
    }
    return true;
}

bool copyFileWithPermissions(const QString &srcPath, const QString &dstPath, QString *error) {
    const QFileInfo srcInfo(srcPath);
    if (!srcInfo.exists() || !srcInfo.isFile()) {
        if (error)
            *error = quesail::trText(QStringLiteral("源文件不存在：%1")).arg(srcPath);
        return false;
    }
    const QString parentDir = QFileInfo(dstPath).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法创建目标目录：%1")).arg(parentDir);
        return false;
    }
    if (QFileInfo::exists(dstPath)) {
        if (QFileInfo(dstPath).isDir()) {
            if (!QDir(dstPath).removeRecursively()) {
                if (error)
                    *error = quesail::trText(QStringLiteral("无法清理目标目录：%1")).arg(dstPath);
                return false;
            }
        } else if (!QFile::remove(dstPath)) {
            if (error)
                *error = quesail::trText(QStringLiteral("无法覆盖目标文件：%1")).arg(dstPath);
            return false;
        }
    }
    if (!QFile::copy(srcPath, dstPath)) {
        if (error)
            *error = quesail::trText(QStringLiteral("复制文件失败：%1 -> %2")).arg(srcPath, dstPath);
        return false;
    }
    QFile::setPermissions(dstPath, QFile::permissions(srcPath));
    return true;
}

bool copyDirectoryRecursively(const QString &srcDirPath, const QString &dstDirPath, QString *error) {
    const QDir srcDir(srcDirPath);
    if (!srcDir.exists()) {
        if (error)
            *error = quesail::trText(QStringLiteral("源目录不存在：%1")).arg(srcDirPath);
        return false;
    }
    if (!QDir().mkpath(dstDirPath)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法创建目标目录：%1")).arg(dstDirPath);
        return false;
    }

    const QFileInfoList entries = srcDir.entryInfoList(
        QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden | QDir::System);
    for (const QFileInfo &entry : entries) {
        const QString srcItem = entry.absoluteFilePath();
        const QString dstItem = QDir(dstDirPath).filePath(entry.fileName());
        if (entry.isSymLink()) {
            if (QFileInfo::exists(dstItem))
                QFile::remove(dstItem);
            if (!QFile::link(entry.symLinkTarget(), dstItem)) {
                if (error)
                    *error = quesail::trText(QStringLiteral("复制符号链接失败：%1 -> %2")).arg(srcItem, dstItem);
                return false;
            }
        } else if (entry.isDir()) {
            if (!copyDirectoryRecursively(srcItem, dstItem, error))
                return false;
        } else {
            if (!copyFileWithPermissions(srcItem, dstItem, error))
                return false;
        }
    }
    return true;
}

bool copyBundleOrFile(const QString &srcPath, const QString &dstPath, QString *error) {
    const QFileInfo info(srcPath);
    if (info.isDir())
        return copyDirectoryRecursively(srcPath, dstPath, error);
    return copyFileWithPermissions(srcPath, dstPath, error);
}

bool removeBundleOrFile(const QString &path, QString *error) {
    const QFileInfo info(path);
    if (!info.exists() && !info.isSymLink())
        return true;
    if (info.isDir() && !info.isSymLink()) {
        if (!QDir(path).removeRecursively()) {
            if (error)
                *error = quesail::trText(QStringLiteral("无法移除目录：%1")).arg(path);
            return false;
        }
        return true;
    }
    if (!QFile::remove(path)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法移除文件：%1")).arg(path);
        return false;
    }
    return true;
}

QString uniqueSiblingTempPath(const QString &path, const QString &tag) {
    const QFileInfo info(path);
    const QString parent = info.absolutePath();
    const QString base = info.fileName();
    for (int i = 0; i < 64; ++i) {
        const QString candidate = QDir(parent).filePath(
            QStringLiteral(".%1.%2.%3").arg(base, tag).arg(i));
        if (!QFileInfo::exists(candidate))
            return candidate;
    }
    return QDir(parent).filePath(
        QStringLiteral(".%1.%2.%3").arg(base, tag, QString::number(QDateTime::currentMSecsSinceEpoch())));
}

} // namespace

QString updateChannelKey(UpdateChannel channel) {
    switch (channel) {
    case UpdateChannel::Stable:
        return QStringLiteral("stable");
    case UpdateChannel::Beta:
        return QStringLiteral("beta");
    }
    return QStringLiteral("stable");
}

UpdateChannel updateChannelFromKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("beta") || lower == QLatin1String("prerelease") ||
        lower == QLatin1String("pre-release") || lower == QLatin1String("preview")) {
        return UpdateChannel::Beta;
    }
    return UpdateChannel::Stable;
}

QString updateChannelLabel(UpdateChannel channel) {
    switch (channel) {
    case UpdateChannel::Stable:
        return QStringLiteral("稳定版 (Stable)");
    case UpdateChannel::Beta:
        return QStringLiteral("测试版 (Beta)");
    }
    return QStringLiteral("稳定版 (Stable)");
}

bool ReleaseArtifact::operator==(const ReleaseArtifact &other) const {
    return std::tie(platform, arch, format, downloadUrl, sha256Hex, signatureHex, byteSize) ==
           std::tie(other.platform, other.arch, other.format, other.downloadUrl,
                    other.sha256Hex, other.signatureHex, other.byteSize);
}

bool ReleaseManifest::operator==(const ReleaseManifest &other) const {
    return std::tie(version, channel, publishedAtIso, releaseNotes, artifacts) ==
           std::tie(other.version, other.channel, other.publishedAtIso, other.releaseNotes, other.artifacts);
}

int compareSemVer(const QString &a, const QString &b) {
    const ParsedSemVer pa = parseSemVer(a);
    const ParsedSemVer pb = parseSemVer(b);
    if (!pa.valid && !pb.valid)
        return QString::compare(a.trimmed(), b.trimmed(), Qt::CaseSensitive) < 0 ? -1
             : (QString::compare(a.trimmed(), b.trimmed(), Qt::CaseSensitive) > 0 ? 1 : 0);
    if (!pa.valid)
        return -1;
    if (!pb.valid)
        return 1;

    const int maxCore = std::max(pa.core.size(), pb.core.size());
    for (int i = 0; i < maxCore; ++i) {
        const qulonglong va = i < pa.core.size() ? pa.core.at(i) : 0;
        const qulonglong vb = i < pb.core.size() ? pb.core.at(i) : 0;
        if (va < vb)
            return -1;
        if (va > vb)
            return 1;
    }

    const bool aHasPre = !pa.preRelease.isEmpty();
    const bool bHasPre = !pb.preRelease.isEmpty();
    if (!aHasPre && !bHasPre)
        return 0;
    if (aHasPre && !bHasPre)
        return -1; // Pre-release has lower precedence than normal version.
    if (!aHasPre && bHasPre)
        return 1;

    const int minPre = std::min(pa.preRelease.size(), pb.preRelease.size());
    for (int i = 0; i < minPre; ++i) {
        const int cmp = comparePreReleaseIdentifier(pa.preRelease.at(i), pb.preRelease.at(i));
        if (cmp != 0)
            return cmp;
    }
    if (pa.preRelease.size() < pb.preRelease.size())
        return -1;
    if (pa.preRelease.size() > pb.preRelease.size())
        return 1;
    return 0;
}

ReleaseManifest parseReleaseManifest(const QByteArray &jsonBytes, QString *error) {
    if (error)
        error->clear();

    if (jsonBytes.isEmpty()) {
        if (error)
            *error = QStringLiteral("更新清单内容为空。");
        return {};
    }
    if (jsonBytes.size() > kMaxManifestBytes) {
        if (error)
            *error = QStringLiteral("更新清单体积超过安全上限。");
        return {};
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = quesail::trText(QStringLiteral("更新清单 JSON 解析失败：%1")).arg(parseError.errorString());
        return {};
    }

    const QJsonObject obj = doc.object();
    ReleaseManifest manifest;

    manifest.version = obj.value(QStringLiteral("version")).toString().trimmed();
    if (manifest.version.isEmpty()) {
        QString tag = obj.value(QStringLiteral("tag_name")).toString().trimmed();
        if (tag.startsWith(QLatin1Char('v')) || tag.startsWith(QLatin1Char('V')))
            tag.remove(0, 1);
        manifest.version = tag;
    }
    if (manifest.version.isEmpty()) {
        if (error)
            *error = QStringLiteral("更新清单缺少 version 字段。");
        return {};
    }

    const QString channelStr = obj.value(QStringLiteral("channel")).toString().trimmed();
    if (!channelStr.isEmpty()) {
        manifest.channel = updateChannelFromKey(channelStr);
    } else if (obj.value(QStringLiteral("prerelease")).toBool(false)) {
        manifest.channel = UpdateChannel::Beta;
    } else {
        manifest.channel = UpdateChannel::Stable;
    }

    manifest.publishedAtIso = obj.value(QStringLiteral("publishedAtIso")).toString().trimmed();
    if (manifest.publishedAtIso.isEmpty())
        manifest.publishedAtIso = obj.value(QStringLiteral("published_at")).toString().trimmed();
    if (manifest.publishedAtIso.isEmpty())
        manifest.publishedAtIso = obj.value(QStringLiteral("publishedAt")).toString().trimmed();

    manifest.releaseNotes = obj.value(QStringLiteral("releaseNotes")).toString();
    if (manifest.releaseNotes.isEmpty())
        manifest.releaseNotes = obj.value(QStringLiteral("release_notes")).toString();
    if (manifest.releaseNotes.isEmpty())
        manifest.releaseNotes = obj.value(QStringLiteral("notes")).toString();
    if (manifest.releaseNotes.isEmpty())
        manifest.releaseNotes = obj.value(QStringLiteral("body")).toString();

    const QJsonValue artifactsVal = obj.contains(QStringLiteral("artifacts"))
                                        ? obj.value(QStringLiteral("artifacts"))
                                        : obj.value(QStringLiteral("assets"));
    if (artifactsVal.isArray()) {
        const QJsonArray arr = artifactsVal.toArray();
        manifest.artifacts.reserve(arr.size());
        for (const QJsonValue &entry : arr) {
            if (!entry.isObject())
                continue;
            const QJsonObject item = entry.toObject();
            ReleaseArtifact artifact;
            artifact.platform = normalizePlatformKey(item.value(QStringLiteral("platform")).toString());
            artifact.arch = normalizeArchKey(item.value(QStringLiteral("arch")).toString());
            artifact.format = item.value(QStringLiteral("format")).toString().trimmed().toLower();
            artifact.downloadUrl = item.value(QStringLiteral("downloadUrl")).toString().trimmed();
            if (artifact.downloadUrl.isEmpty())
                artifact.downloadUrl = item.value(QStringLiteral("url")).toString().trimmed();
            if (artifact.downloadUrl.isEmpty())
                artifact.downloadUrl = item.value(QStringLiteral("download_url")).toString().trimmed();

            artifact.sha256Hex = item.value(QStringLiteral("sha256Hex")).toString().trimmed().toLower();
            if (artifact.sha256Hex.isEmpty())
                artifact.sha256Hex = item.value(QStringLiteral("sha256")).toString().trimmed().toLower();

            artifact.signatureHex = item.value(QStringLiteral("signatureHex")).toString().trimmed().toLower();
            if (artifact.signatureHex.isEmpty())
                artifact.signatureHex = item.value(QStringLiteral("signature")).toString().trimmed().toLower();

            const QJsonValue sizeVal = item.contains(QStringLiteral("byteSize"))
                                           ? item.value(QStringLiteral("byteSize"))
                                           : item.value(QStringLiteral("size"));
            artifact.byteSize = std::max<qint64>(0, sizeVal.toVariant().toLongLong());

            if (!artifact.platform.isEmpty() || !artifact.downloadUrl.isEmpty())
                manifest.artifacts.append(artifact);
        }
    }

    return manifest;
}

bool isAuxiliaryComponentArtifact(const ReleaseArtifact &artifact) {
    const int slashIdx = artifact.downloadUrl.lastIndexOf(QLatin1Char('/'));
    const QString fileLower = (slashIdx >= 0 ? artifact.downloadUrl.mid(slashIdx + 1) : artifact.downloadUrl)
                                  .trimmed()
                                  .toLower();
    return fileLower.contains(QLatin1String("-driver-")) ||
           fileLower.contains(QLatin1String("-drivers-")) ||
           fileLower.contains(QLatin1String("-jre-")) ||
           fileLower.contains(QLatin1String("-worker-"));
}

int scoreArtifactForPlatform(const ReleaseArtifact &artifact,
                             const QString &targetPlatform,
                             const QString &targetArch) {
    const QString artArch = normalizeArchKey(artifact.arch);
    int score = -1;
    if (!targetArch.isEmpty() && artArch == targetArch)
        score = 100;
    else if (targetArch.isEmpty() || artArch == QLatin1String("universal") || artArch == QLatin1String("any"))
        score = 50;
    if (score < 0)
        return -1;

    const QString fmt = artifact.format.trimmed().toLower();
    const int slashIdx = artifact.downloadUrl.lastIndexOf(QLatin1Char('/'));
    const QString fileLower = (slashIdx >= 0 ? artifact.downloadUrl.mid(slashIdx + 1) : artifact.downloadUrl)
                                  .trimmed()
                                  .toLower();

    if (targetPlatform == QLatin1String("macos")) {
        if (fmt == QLatin1String("pkg") || fmt == QLatin1String("dmg"))
            score += 30;
        else if (fmt == QLatin1String("zip"))
            score += 10;
    } else if (targetPlatform == QLatin1String("windows")) {
        if (fmt == QLatin1String("exe") || fmt == QLatin1String("msi"))
            score += 30;
        else if (fmt == QLatin1String("zip"))
            score += 10;
        if (fileLower.contains(QLatin1String("win11")))
            score += 4;
        else if (fileLower.contains(QLatin1String("win10")))
            score += 3;
    } else if (targetPlatform == QLatin1String("linux") ||
               targetPlatform == QLatin1String("uos") ||
               targetPlatform == QLatin1String("kylin")) {
        if (fmt == QLatin1String("deb") || fmt == QLatin1String("rpm") || fmt == QLatin1String("appimage"))
            score += 30;
        else if (fmt == QLatin1String("pkg.tar.zst"))
            score += 25;
        else if (fmt == QLatin1String("tar.gz"))
            score += 10;
    } else if (targetPlatform == QLatin1String("harmonyos")) {
        if (fmt == QLatin1String("hap"))
            score += 30;
    }

    if (!fileLower.contains(QLatin1String("-portable")))
        score += 5;

    return score;
}

std::optional<ReleaseArtifact> selectArtifactForPlatform(const ReleaseManifest &manifest,
                                                         const QString &platform,
                                                         const QString &arch) {
    const QString targetPlatform = normalizePlatformKey(platform);
    const QString targetArch = normalizeArchKey(arch);
    if (targetPlatform.isEmpty())
        return std::nullopt;

    std::optional<ReleaseArtifact> best;
    int bestScore = -1;
    for (const ReleaseArtifact &artifact : manifest.artifacts) {
        if (normalizePlatformKey(artifact.platform) != targetPlatform)
            continue;
        if (isAuxiliaryComponentArtifact(artifact))
            continue;
        const int score = scoreArtifactForPlatform(artifact, targetPlatform, targetArch);
        if (score > bestScore) {
            bestScore = score;
            best = artifact;
        }
    }

    return best;
}

UpdateCheckResult evaluateUpdateAvailability(const QString &currentVersion,
                                             UpdateChannel channel,
                                             const QString &platform,
                                             const QString &arch,
                                             const QByteArray &manifestJson) {
    UpdateCheckResult result;
    result.currentVersion = currentVersion.trimmed();

    QString parseError;
    const ReleaseManifest manifest = parseReleaseManifest(manifestJson, &parseError);
    if (!parseError.isEmpty()) {
        result.error = parseError;
        return result;
    }

    result.manifest = manifest;
    result.latestVersion = manifest.version;
    result.matchedArtifact = selectArtifactForPlatform(manifest, platform, arch);

    // Stable channel ignores Beta manifests. Beta channel accepts both Beta and Stable manifests.
    if (channel == UpdateChannel::Stable && manifest.channel == UpdateChannel::Beta) {
        result.hasUpdate = false;
        return result;
    }

    if (compareSemVer(result.currentVersion, manifest.version) >= 0) {
        result.hasUpdate = false;
        return result;
    }

    if (!result.matchedArtifact.has_value()) {
        result.hasUpdate = false;
        result.error = quesail::trText(QStringLiteral("发现新版本 %1，但当前平台（%2 / %3）暂无匹配安装包。"))
                           .arg(manifest.version, platform, arch);
        return result;
    }

    result.hasUpdate = true;
    return result;
}

UpdateVerificationResult verifyFileSha256(const QString &filePath,
                                          const QString &expectedSha256Hex,
                                          const QString &signatureHex) {
    return verifyFileSha256Cancellable(filePath, expectedSha256Hex, signatureHex, {});
}

UpdateVerificationResult verifyFileSha256Cancellable(const QString &filePath,
                                                     const QString &expectedSha256Hex,
                                                     const QString &signatureHex,
                                                     const Cancellation &cancel) {
    UpdateVerificationResult result;

    const QFileInfo info(filePath);
    if (filePath.trimmed().isEmpty() || !info.exists() || !info.isFile()) {
        result.error = quesail::trText(QStringLiteral("安装包文件不存在：%1")).arg(filePath);
        return result;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = quesail::trText(QStringLiteral("无法读取安装包文件：%1")).arg(file.errorString());
        return result;
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buffer;
    buffer.resize(static_cast<int>(kHashChunkBytes));
    qint64 totalBytes = 0;

    while (!file.atEnd()) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.error = QStringLiteral("文件校验已取消。");
            return result;
        }
        const qint64 readBytes = file.read(buffer.data(), buffer.size());
        if (readBytes < 0) {
            result.error = quesail::trText(QStringLiteral("读取安装包时出错：%1")).arg(file.errorString());
            return result;
        }
        if (readBytes == 0)
            break;
        hash.addData(buffer.constData(), static_cast<int>(readBytes));
        totalBytes += readBytes;
    }

    result.actualBytes = totalBytes;
    result.actualSha256Hex = QString::fromLatin1(hash.result().toHex()).toLower();

    const QString expectedNormalized = expectedSha256Hex.trimmed().toLower();
    if (!isValidSha256Hex(expectedNormalized)) {
        result.sha256Valid = false;
        result.error = QStringLiteral("期望的 SHA-256 校验和格式无效（应为 64 位十六进制字符）。");
    } else {
        result.sha256Valid = (result.actualSha256Hex == expectedNormalized);
        if (!result.sha256Valid) {
            result.error = quesail::trText(QStringLiteral("SHA-256 校验失败：期望 %1，实际 %2。"))
                               .arg(expectedNormalized, result.actualSha256Hex);
        }
    }

    const QString sigNormalized = signatureHex.trimmed();
    if (!sigNormalized.isEmpty()) {
        result.signatureFormatValid = isValidSignatureHexFormat(sigNormalized);
        if (!result.signatureFormatValid) {
            const QString sigErr = QStringLiteral("签名格式无效（应为至少 64 位偶数长度的十六进制字符串）。");
            result.error = result.error.isEmpty() ? sigErr : (result.error + QLatin1Char(' ') + sigErr);
        }
    } else {
        result.signatureFormatValid = false;
    }

    return result;
}

UpdateVerificationResult verifyReleaseArtifactCryptographic(const QString &filePath,
                                                          const QString &expectedSha256Hex,
                                                          const QString &signatureHex,
                                                          const QString &trustedEd25519PublicKeyHex,
                                                          const Cancellation &cancel) {
    UpdateVerificationResult result =
        verifyFileSha256Cancellable(filePath, expectedSha256Hex, signatureHex, cancel);
    if (!result.sha256Valid) {
        result.signatureCryptographicValid = false;
        return result;
    }

    const QString sigNormalized = signatureHex.trimmed().toLower();
    if (!result.signatureFormatValid || sigNormalized.size() != 128) {
        result.signatureFormatValid = false;
        result.signatureCryptographicValid = false;
        result.error = QStringLiteral("Ed25519 签名格式无效（需要 64 字节 / 128 位十六进制字符串）。");
        return result;
    }

    const QByteArray signedPayload = expectedSha256Hex.trimmed().toLower().toLatin1();
    QString verifyErr;
    if (!verifyEd25519Hex(signedPayload, sigNormalized, trustedEd25519PublicKeyHex, &verifyErr)) {
        result.signatureCryptographicValid = false;
        result.error = verifyErr.isEmpty()
                           ? QStringLiteral("安装包 Ed25519 数字签名校验失败。")
                           : verifyErr;
        return result;
    }

    result.signatureCryptographicValid = true;
    result.error.clear();
    return result;
}

QString renderHomebrewCaskFormula(const PackageManagerMetadata &meta) {
    QString ver = meta.version.trimmed();
    if (ver.startsWith(QLatin1Char('v')) || ver.startsWith(QLatin1Char('V')))
        ver.remove(0, 1);
    ver.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('"'), QLatin1String("\\\""));

    QString armSha = meta.macosArm64Sha256.trimmed().toLower();
    armSha.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('"'), QLatin1String("\\\""));

    const QString shaLine = armSha.isEmpty()
                                ? QStringLiteral("  sha256 :no_check")
                                : QStringLiteral("  sha256 arm: \"%1\", intel: :no_check").arg(armSha);

    return QStringLiteral(
               "cask \"quesail\" do\n"
               "  arch arm: \"Arm\", intel: \"Intel\"\n"
               "\n"
               "  version \"%1\"\n"
               "%2\n"
               "\n"
               "  url \"https://github.com/duhbbx/Quesail/releases/download/v#{version}/Quesail-#{version}-macOS-#{arch}-Portable.zip\"\n"
               "  name \"Quesail\"\n"
               "  desc \"Cross-platform database and infrastructure workbench with AI assistant and MCP server\"\n"
               "  homepage \"https://github.com/duhbbx/Quesail\"\n"
               "\n"
               "  livecheck do\n"
               "    url :url\n"
               "    strategy :github_latest\n"
               "  end\n"
               "\n"
               "  depends_on macos: \">= :monterey\"\n"
               "\n"
               "  app \"Quesail.app\"\n"
               "  binary \"#{appdir}/Quesail.app/Contents/MacOS/quesail-cli\", target: \"quesail-cli\"\n"
               "\n"
               "  zap trash: [\n"
               "    \"~/Library/Application Support/Quesail\",\n"
               "    \"~/Library/Caches/Quesail\",\n"
               "    \"~/Library/Logs/Quesail\",\n"
               "    \"~/Library/Preferences/app.quesail.database.plist\",\n"
               "  ]\n"
               "end\n")
        .arg(ver, shaLine);
}

QString renderScoopManifestJson(const PackageManagerMetadata &meta) {
    QString ver = meta.version.trimmed();
    if (ver.startsWith(QLatin1Char('v')) || ver.startsWith(QLatin1Char('V')))
        ver.remove(0, 1);

    const QString winSha = meta.windowsX64Sha256.trimmed().toLower();

    QJsonObject arch64;
    arch64.insert(
        QStringLiteral("url"),
        QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/v%1/Quesail-%1-Win10-x64-Portable.zip")
            .arg(ver));
    if (!winSha.isEmpty())
        arch64.insert(QStringLiteral("hash"), winSha);
    arch64.insert(QStringLiteral("extract_dir"), QStringLiteral("Quesail-Win10-x64"));

    QJsonObject architecture;
    architecture.insert(QStringLiteral("64bit"), arch64);

    QJsonObject checkver;
    checkver.insert(QStringLiteral("github"), QStringLiteral("https://github.com/duhbbx/Quesail"));

    QJsonObject autoupdate64;
    autoupdate64.insert(
        QStringLiteral("url"),
        QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/v$version/Quesail-$version-Win10-x64-Portable.zip"));
    QJsonObject autoupdateArch;
    autoupdateArch.insert(QStringLiteral("64bit"), autoupdate64);
    QJsonObject autoupdate;
    autoupdate.insert(QStringLiteral("architecture"), autoupdateArch);

    QJsonObject root;
    root.insert(QStringLiteral("$schema"),
                QStringLiteral("https://raw.githubusercontent.com/ScoopInstaller/Scoop/master/schema.json"));
    root.insert(QStringLiteral("version"), ver);
    root.insert(QStringLiteral("description"),
                QStringLiteral("Cross-platform database and infrastructure workbench with AI assistant and local MCP server"));
    root.insert(QStringLiteral("homepage"), QStringLiteral("https://github.com/duhbbx/Quesail"));
    root.insert(QStringLiteral("license"), QStringLiteral("Apache-2.0"));
    root.insert(QStringLiteral("architecture"), architecture);
    root.insert(QStringLiteral("bin"),
                QJsonArray{QStringLiteral("quesail.exe"), QStringLiteral("quesail-cli.exe")});
    root.insert(QStringLiteral("shortcuts"),
                QJsonArray{QJsonArray{QStringLiteral("quesail.exe"), QStringLiteral("Quesail")}});
    root.insert(QStringLiteral("checkver"), checkver);
    root.insert(QStringLiteral("autoupdate"), autoupdate);

    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

UpdateInstallPlan planUpdateInstall(const QString &stagedPackagePath,
                                    const QString &targetInstallPath,
                                    const QString &backupDir,
                                    bool hasUnsavedDrafts,
                                    bool hasRunningTasks) {
    UpdateInstallPlan plan;
    plan.stagedPackagePath = stagedPackagePath.trimmed();
    plan.targetPath = targetInstallPath.trimmed();

    QStringList blockers;
    if (hasUnsavedDrafts)
        blockers.append(QStringLiteral("存在未保存的编辑器草稿，请先保存或关闭后再安装更新"));
    if (hasRunningTasks)
        blockers.append(QStringLiteral("存在正在运行的后台任务，请等待完成或取消后再安装更新"));
    if (!blockers.isEmpty()) {
        plan.ready = false;
        plan.error = blockers.join(QStringLiteral("；")) + QStringLiteral("。");
        return plan;
    }

    if (plan.stagedPackagePath.isEmpty() || !QFileInfo::exists(plan.stagedPackagePath)) {
        plan.ready = false;
        plan.error = quesail::trText(QStringLiteral("已暂存的安装包不存在：%1")).arg(plan.stagedPackagePath);
        return plan;
    }

    if (plan.targetPath.isEmpty()) {
        plan.ready = false;
        plan.error = QStringLiteral("目标安装路径不能为空。");
        return plan;
    }

    const QString cleanBackupDir = backupDir.trimmed();
    if (cleanBackupDir.isEmpty()) {
        plan.ready = false;
        plan.error = QStringLiteral("备份目录不能为空。");
        return plan;
    }

    const QFileInfo targetInfo(plan.targetPath);
    const QString baseName = targetInfo.fileName().isEmpty() ? QStringLiteral("Quesail") : targetInfo.fileName();
    plan.backupPath = QDir(cleanBackupDir).filePath(baseName + QStringLiteral(".backup"));

    plan.steps = QStringList{
        QStringLiteral("1. 检查工作区安全状态（无未保存草稿、无运行中后台任务）"),
        quesail::trText(QStringLiteral("2. 校验暂存安装包完整性：%1")).arg(plan.stagedPackagePath),
        quesail::trText(QStringLiteral("3. 备份当前安装目标 %1 至 %2")).arg(plan.targetPath, plan.backupPath),
        quesail::trText(QStringLiteral("4. 替换并部署新版本至 %1")).arg(plan.targetPath),
        quesail::trText(QStringLiteral("5. 如部署失败，自动从 %1 回滚恢复")).arg(plan.backupPath),
    };
    plan.ready = true;
    return plan;
}

bool applyUpdateStage(const UpdateInstallPlan &plan, QString *error) {
    if (error)
        error->clear();

    if (!plan.ready) {
        if (error)
            *error = plan.error.isEmpty() ? QStringLiteral("安装计划未就绪，无法执行暂存部署。") : plan.error;
        return false;
    }
    if (!QFileInfo::exists(plan.stagedPackagePath)) {
        if (error)
            *error = quesail::trText(QStringLiteral("暂存安装包不存在：%1")).arg(plan.stagedPackagePath);
        return false;
    }

    const bool hadTarget = QFileInfo::exists(plan.targetPath);
    if (hadTarget) {
        if (QFileInfo::exists(plan.backupPath) && !removeBundleOrFile(plan.backupPath, error))
            return false;
        if (!copyBundleOrFile(plan.targetPath, plan.backupPath, error))
            return false;
    }

    const QString tempOld = uniqueSiblingTempPath(plan.targetPath, QStringLiteral("pre-stage"));
    bool movedOld = false;
    if (hadTarget) {
        if (!QDir().rename(plan.targetPath, tempOld)) {
            if (!removeBundleOrFile(plan.targetPath, error))
                return false;
        } else {
            movedOld = true;
        }
    }

    QString copyErr;
    if (!copyBundleOrFile(plan.stagedPackagePath, plan.targetPath, &copyErr)) {
        if (movedOld) {
            removeBundleOrFile(plan.targetPath, nullptr);
            QDir().rename(tempOld, plan.targetPath);
        } else if (hadTarget) {
            rollbackUpdateStage(plan, nullptr);
        }
        if (error)
            *error = copyErr;
        return false;
    }

    if (movedOld)
        removeBundleOrFile(tempOld, nullptr);
    return true;
}

bool rollbackUpdateStage(const UpdateInstallPlan &plan, QString *error) {
    if (error)
        error->clear();

    if (plan.backupPath.trimmed().isEmpty() || plan.targetPath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("回滚失败：备份路径或目标路径为空。");
        return false;
    }
    if (!QFileInfo::exists(plan.backupPath)) {
        if (error)
            *error = quesail::trText(QStringLiteral("回滚失败：备份路径不存在（%1）。")).arg(plan.backupPath);
        return false;
    }

    const bool hadTarget = QFileInfo::exists(plan.targetPath) || QFileInfo(plan.targetPath).isSymLink();
    const QString tempFailed = uniqueSiblingTempPath(plan.targetPath, QStringLiteral("pre-rollback"));
    bool movedFailed = false;
    if (hadTarget) {
        if (QDir().rename(plan.targetPath, tempFailed)) {
            movedFailed = true;
        } else if (!removeBundleOrFile(plan.targetPath, error)) {
            return false;
        }
    }

    QString restoreErr;
    if (!copyBundleOrFile(plan.backupPath, plan.targetPath, &restoreErr)) {
        if (movedFailed)
            QDir().rename(tempFailed, plan.targetPath);
        if (error)
            *error = restoreErr;
        return false;
    }

    if (movedFailed)
        removeBundleOrFile(tempFailed, nullptr);
    return true;
}

QString currentUpdatePlatform() {
#if defined(Q_OS_MACOS)
    return QStringLiteral("macos");
#elif defined(Q_OS_WIN)
    return QStringLiteral("windows");
#elif defined(Q_OS_HARMONYOS) || defined(__OHOS__)
    return QStringLiteral("harmonyos");
#elif defined(Q_OS_LINUX)
    QFile osRelease(QStringLiteral("/etc/os-release"));
    if (osRelease.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromUtf8(osRelease.read(4096)).toLower();
        if (text.contains(QLatin1String("id=uos")) || text.contains(QLatin1String("id=\"uos\"")) ||
            text.contains(QLatin1String("uniontech"))) {
            return QStringLiteral("uos");
        }
        if (text.contains(QLatin1String("id=kylin")) || text.contains(QLatin1String("id=\"kylin\"")) ||
            text.contains(QLatin1String("kylinos"))) {
            return QStringLiteral("kylin");
        }
    }
    return QStringLiteral("linux");
#else
    return QStringLiteral("linux");
#endif
}

QString currentUpdateArch() {
#if defined(Q_OS_MACOS)
#if defined(__aarch64__) || defined(__arm64__)
    return QStringLiteral("arm64");
#elif defined(__x86_64__)
    return QStringLiteral("x86_64");
#endif
#endif
    return normalizeArchKey(QSysInfo::currentCpuArchitecture());
}

std::optional<ReleaseManifest> selectLatestReleaseManifest(const QVector<ReleaseManifest> &manifests,
                                                           UpdateChannel channel) {
    std::optional<ReleaseManifest> best;
    for (const ReleaseManifest &candidate : manifests) {
        if (candidate.channel != channel || candidate.version.trimmed().isEmpty())
            continue;
        if (!best.has_value()) {
            best = candidate;
            continue;
        }
        const int cmp = compareSemVer(candidate.version, best->version);
        if (cmp > 0 ||
            (cmp == 0 && !candidate.publishedAtIso.trimmed().isEmpty() &&
             candidate.publishedAtIso > best->publishedAtIso)) {
            best = candidate;
        }
    }
    return best;
}

bool shouldNotifyAboutUpdate(const QString &candidateVersion,
                             const UpdateReminderPolicy &policy,
                             qint64 nowEpochMs) {
    if (!policy.autoCheckEnabled || candidateVersion.trimmed().isEmpty())
        return false;
    if (policy.snoozedUntilEpochMs > 0 && nowEpochMs < policy.snoozedUntilEpochMs)
        return false;
    const QString skipped = policy.skippedVersion.trimmed();
    if (!skipped.isEmpty() && compareSemVer(candidateVersion, skipped) <= 0)
        return false;
    return true;
}

qint64 computeUpdateSnoozeDeadlineMs(qint64 nowEpochMs, int delayDays) {
    const int clampedDays = qBound(1, delayDays, 90);
    return nowEpochMs + qint64(clampedDays) * 86400LL * 1000LL;
}

UpdateTransferTimeouts normalizeUpdateTransferTimeouts(const UpdateTransferTimeouts &raw) {
    UpdateTransferTimeouts out;
    out.connectTimeoutMs = qBound(2000, raw.connectTimeoutMs, 120000);
    out.readTimeoutMs = qBound(5000, raw.readTimeoutMs, 600000);
    return out;
}

QString formatManualUpdateCheckStatus(bool checkSucceeded,
                                      bool updateAvailable,
                                      const QString &latestVersion,
                                      const QString &errorText) {
    if (!checkSucceeded) {
        const QString err = errorText.trimmed();
        return err.isEmpty()
            ? QStringLiteral("检查更新失败：请检查网络连接后重试。")
            : quesail::trText(QStringLiteral("检查更新失败：%1")).arg(err);
    }
    if (updateAvailable) {
        const QString ver = latestVersion.trimmed().isEmpty() ? QStringLiteral("new") : latestVersion.trimmed();
        return quesail::trText(QStringLiteral("发现新版本 %1，可在后台下载或稍后安装。")).arg(ver);
    }
    return QStringLiteral("当前已是最新版本。");
}

bool shouldPresentUpdateNoticeNonModally(bool userInActiveEditor) {
    return userInActiveEditor;
}

AppInstallMode detectCurrentInstallMode(const QString &appDirPath) {
    const QString dirPath = appDirPath.isEmpty() ? QCoreApplication::applicationDirPath() : appDirPath;
    if (dirPath.isEmpty())
        return AppInstallMode::Portable;
#if defined(Q_OS_MACOS)
    const int appIdx = dirPath.indexOf(QLatin1String(".app/Contents/MacOS"), 0, Qt::CaseInsensitive);
    if (appIdx >= 0) {
        const QString bundleRoot = dirPath.left(appIdx + 4);
        const QFileInfo bundleInfo(bundleRoot);
        const QFileInfo parentInfo(bundleInfo.absolutePath());
        if (bundleInfo.exists() && (bundleInfo.isWritable() || parentInfo.isWritable()))
            return AppInstallMode::MacAppBundle;
        return AppInstallMode::SystemPackage;
    }
    return AppInstallMode::Portable;
#elif defined(Q_OS_WIN)
    const QDir dir(dirPath);
    if (dir.exists(QStringLiteral("unins000.exe")) || dir.exists(QStringLiteral("uninstall.exe")))
        return AppInstallMode::WindowsInstaller;
    return AppInstallMode::Portable;
#else
    if (dirPath.startsWith(QLatin1String("/usr/bin")) ||
        dirPath.startsWith(QLatin1String("/usr/local/bin")) ||
        dirPath.startsWith(QLatin1String("/opt/"))) {
        const QFileInfo info(dirPath);
        if (!info.isWritable())
            return AppInstallMode::SystemPackage;
    }
    return AppInstallMode::Portable;
#endif
}

QString detectLinuxGlibcVersion() {
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
    const char *ver = gnu_get_libc_version();
    return ver ? QString::fromLatin1(ver).trimmed() : QString();
#else
    return QString();
#endif
}

static bool glibcVersionLessThan(const QString &actual, int majorReq, int minorReq) {
    const QStringList parts = actual.trimmed().split(QLatin1Char('.'));
    if (parts.isEmpty())
        return false;
    bool okMaj = false;
    const int maj = parts.at(0).toInt(&okMaj);
    if (!okMaj)
        return false;
    int min = 0;
    if (parts.size() > 1)
        min = parts.at(1).toInt();
    if (maj != majorReq)
        return maj < majorReq;
    return min < minorReq;
}

static int scoreHostArtifact(const ReleaseArtifact &artifact,
                             const QString &platform,
                             const QString &arch,
                             AppInstallMode installMode,
                             const QString &linuxGlibcVersion) {
    const QString artPlat = normalizePlatformKey(artifact.platform);
    const QString artArch = normalizeArchKey(artifact.arch);
    const QString fmt = artifact.format.trimmed().toLower();
    const QString fileLower = QUrl(artifact.downloadUrl).fileName().toLower();
    const QString normPlat = normalizePlatformKey(platform);
    const QString normArch = normalizeArchKey(arch);

    if (fileLower.contains(QLatin1String("drivers-offline")) ||
        fileLower.contains(QLatin1String("-jre-")) ||
        fileLower.contains(QLatin1String("-driver-")) ||
        fileLower.contains(QLatin1String("-worker-")) ||
        fileLower.contains(QLatin1String("full-oss"))) {
        return -1;
    }

    const bool isLinuxFamily = (normPlat == QLatin1String("linux") ||
                                normPlat == QLatin1String("kylin") ||
                                normPlat == QLatin1String("uos"));
    const bool artLinuxFamily = (artPlat == QLatin1String("linux") ||
                                 artPlat == QLatin1String("kylin") ||
                                 artPlat == QLatin1String("uos"));
    if (isLinuxFamily) {
        if (!artLinuxFamily)
            return -1;
    } else if (artPlat != normPlat) {
        return -1;
    }

    if (artArch != normArch && artArch != QLatin1String("universal"))
        return -1;

    int score = (artArch == normArch) ? 500 : 200;

    if (normPlat == QLatin1String("macos")) {
        if (installMode == AppInstallMode::MacAppBundle) {
            if (fmt == QLatin1String("zip")) score += 400;
            else if (fmt == QLatin1String("pkg")) score += 250;
            else if (fmt == QLatin1String("dmg")) score += 150;
        } else {
            if (fmt == QLatin1String("pkg")) score += 400;
            else if (fmt == QLatin1String("zip")) score += 250;
            else if (fmt == QLatin1String("dmg")) score += 150;
        }
        return score;
    }

    if (normPlat == QLatin1String("windows")) {
        const bool isWin78File = fileLower.contains(QLatin1String("win7")) ||
                                 fileLower.contains(QLatin1String("win8"));
#if defined(QUESAIL_WIN7)
        score += isWin78File ? 300 : -200;
#else
        score += isWin78File ? -200 : 300;
#endif
        if (installMode == AppInstallMode::WindowsInstaller) {
            if (fmt == QLatin1String("exe") || fmt == QLatin1String("msi")) score += 200;
            else if (fmt == QLatin1String("zip")) score += 100;
        } else {
            if (fmt == QLatin1String("zip")) score += 200;
            else if (fmt == QLatin1String("exe") || fmt == QLatin1String("msi")) score += 100;
        }
        return score;
    }

    if (isLinuxFamily) {
        const bool isGlibc231Art = fileLower.contains(QLatin1String("glibc231")) ||
                                   fileLower.contains(QLatin1String("kylin-v10-sp1"));
        const bool isUniversal = fileLower.contains(QLatin1String("linux-x86_64-portable")) ||
                                 fileLower.contains(QLatin1String("linux-aarch64-portable"));
        const bool needsGlibc231 = !linuxGlibcVersion.isEmpty() &&
                                   !glibcVersionLessThan(linuxGlibcVersion, 2, 31) &&
                                   glibcVersionLessThan(linuxGlibcVersion, 2, 34);

        if (needsGlibc231) {
            if (isGlibc231Art) score += 400;
            else score -= 300;
        } else {
            if (isGlibc231Art) score -= 150;
            else if (isUniversal) score += 250;
        }

        if (installMode == AppInstallMode::SystemPackage) {
            if (fmt == QLatin1String("deb") || fmt == QLatin1String("rpm") || fmt == QLatin1String("pkg.tar.zst"))
                score += 180;
            else if (fmt == QLatin1String("tar.gz"))
                score += 80;
        } else {
            if (fmt == QLatin1String("tar.gz") || fmt == QLatin1String("appimage"))
                score += 180;
            else if (fmt == QLatin1String("deb") || fmt == QLatin1String("rpm"))
                score += 80;
        }
        return score;
    }

    return score;
}

std::optional<ReleaseArtifact> selectArtifactForHost(const ReleaseManifest &manifest,
                                                     const QString &platform,
                                                     const QString &arch,
                                                     AppInstallMode installMode,
                                                     const QString &linuxGlibcVersion) {
    int bestScore = -1;
    std::optional<ReleaseArtifact> best;
    for (const ReleaseArtifact &artifact : manifest.artifacts) {
        const int s = scoreHostArtifact(artifact, platform, arch, installMode, linuxGlibcVersion);
        if (s > bestScore) {
            bestScore = s;
            best = artifact;
        }
    }
    if (best.has_value())
        return best;
    return selectArtifactForPlatform(manifest, platform, arch);
}

QString stripDownloadMatrixFromNotes(const QString &markdown) {
    if (markdown.isEmpty())
        return {};
    static const QRegularExpression kMatrixHeading(
        QStringLiteral("(?m)^##\\s+(?:Download Matrix|下载矩阵)\\b.*$"));
    const auto m = kMatrixHeading.match(markdown);
    if (m.hasMatch())
        return markdown.left(int(m.capturedStart())).trimmed();
    return markdown.trimmed();
}

QVector<ChangelogReleaseEntry> parseGithubReleasesChangelog(const QByteArray &jsonBytes,
                                                            QString *error) {
    QVector<ChangelogReleaseEntry> entries;
    if (error)
        error->clear();
    if (jsonBytes.trimmed().isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("更新日志响应为空。"));
        return entries;
    }
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isArray()) {
        if (error)
            *error = quesail::trText(QStringLiteral("更新日志 JSON 格式无效。"));
        return entries;
    }
    const QJsonArray arr = doc.array();
    for (const QJsonValue &val : arr) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        if (obj.value(QStringLiteral("draft")).toBool(false))
            continue;
        const QString tag = obj.value(QStringLiteral("tag_name")).toString().trimmed();
        if (tag.isEmpty() || !tag.startsWith(QLatin1Char('v')))
            continue;
        QString version = tag.mid(1);
        if (version.isEmpty() || !version.at(0).isDigit())
            continue;
        ChangelogReleaseEntry entry;
        entry.tag = tag;
        entry.version = version;
        entry.publishedAtIso = obj.value(QStringLiteral("published_at")).toString().trimmed();
        entry.summaryMarkdown = stripDownloadMatrixFromNotes(
            obj.value(QStringLiteral("body")).toString());
        entry.htmlUrl = QUrl(obj.value(QStringLiteral("html_url")).toString().trimmed());
        entry.isPrerelease = obj.value(QStringLiteral("prerelease")).toBool(false);
        entries.push_back(std::move(entry));
    }
    if (!entries.isEmpty())
        entries[0].isNewest = true;
    return entries;
}

SelfUpdateCommandSpec buildSelfUpdateCommandSpec(const QString &stagedPackagePath,
                                                 const QString &currentAppPath,
                                                 AppInstallMode mode,
                                                 qint64 currentPid,
                                                 const QString &workDir) {
    SelfUpdateCommandSpec spec;
    const QFileInfo pkgInfo(stagedPackagePath);
    if (!pkgInfo.exists() || !pkgInfo.isFile()) {
        spec.error = quesail::trText(QStringLiteral("更新包文件不存在：%1")).arg(stagedPackagePath);
        return spec;
    }
    const QString fmt = pkgInfo.fileName().toLower();
    const QString cleanWork = workDir.isEmpty() ? pkgInfo.absolutePath() : workDir;
    const QString pidStr = QString::number(qMax<qint64>(1, currentPid));

    auto shQuote = [](QString s) -> QString {
        s.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + s + QLatin1Char('\'');
    };

    if (mode == AppInstallMode::WindowsInstaller && fmt.endsWith(QLatin1String(".exe"))) {
        spec.program = pkgInfo.absoluteFilePath();
        spec.arguments = QStringList{
            QStringLiteral("/SILENT"),
            QStringLiteral("/CLOSEAPPLICATIONS"),
            QStringLiteral("/RESTARTAPPLICATIONS"),
            QStringLiteral("/NORESTART")
        };
        return spec;
    }

    if (mode == AppInstallMode::Portable && fmt.endsWith(QLatin1String(".zip"))) {
        // Windows portable self-update via detached PowerShell script
        const QString psPath = QDir(cleanWork).filePath(QStringLiteral("apply-update.ps1"));
        const QString appDir = QFileInfo(currentAppPath).isDir()
            ? QFileInfo(currentAppPath).absoluteFilePath()
            : QFileInfo(currentAppPath).absolutePath();
        const QString exePath = QFileInfo(currentAppPath).isFile()
            ? QFileInfo(currentAppPath).absoluteFilePath()
            : QDir(appDir).filePath(QStringLiteral("quesail.exe"));
        auto psQuote = [](QString s) -> QString {
            s.replace(QLatin1Char('\''), QStringLiteral("''"));
            return QLatin1Char('\'') + s + QLatin1Char('\'');
        };
        spec.helperScriptPath = psPath;
        spec.helperScriptContent = QStringLiteral(
            "$pidToWait = %1\n"
            "$zipPath = %2\n"
            "$appDir = %3\n"
            "$exePath = %4\n"
            "$stage = Join-Path $env:TEMP ('quesail-stage-' + [guid]::NewGuid().ToString('N'))\n"
            "$backup = $appDir + '.update-bak'\n"
            "for ($i = 0; $i -lt 120; $i++) {\n"
            "  if (-not (Get-Process -Id $pidToWait -ErrorAction SilentlyContinue)) { break }\n"
            "  Start-Sleep -Milliseconds 250\n"
            "}\n"
            "Expand-Archive -LiteralPath $zipPath -DestinationPath $stage -Force\n"
            "$src = $stage\n"
            "$sub = Get-ChildItem -LiteralPath $stage -Directory | Select-Object -First 1\n"
            "if ($sub -and (Test-Path (Join-Path $sub.FullName 'quesail.exe'))) { $src = $sub.FullName }\n"
            "if (Test-Path $backup) { Remove-Item -LiteralPath $backup -Recurse -Force }\n"
            "try {\n"
            "  Copy-Item -LiteralPath $appDir -Destination $backup -Recurse -Force\n"
            "  Copy-Item -Path (Join-Path $src '*') -Destination $appDir -Recurse -Force\n"
            "} catch {\n"
            "  if (Test-Path $backup) { Copy-Item -Path (Join-Path $backup '*') -Destination $appDir -Recurse -Force }\n"
            "  exit 1\n"
            "} finally {\n"
            "  if (Test-Path $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }\n"
            "}\n"
            "if (Test-Path $exePath) { Start-Process -FilePath $exePath }\n")
            .arg(pidStr, psQuote(pkgInfo.absoluteFilePath()), psQuote(appDir), psQuote(exePath));
        spec.program = QStringLiteral("powershell.exe");
        spec.arguments = QStringList{
            QStringLiteral("-NoProfile"),
            QStringLiteral("-ExecutionPolicy"),
            QStringLiteral("Bypass"),
            QStringLiteral("-File"),
            psPath
        };
        return spec;
    }

    if (mode == AppInstallMode::MacAppBundle && fmt.endsWith(QLatin1String(".zip"))) {
        QString bundlePath = currentAppPath;
        const int idx = bundlePath.indexOf(QLatin1String(".app/Contents/MacOS"), 0, Qt::CaseInsensitive);
        if (idx >= 0)
            bundlePath = bundlePath.left(idx + 4);
        const QString shPath = QDir(cleanWork).filePath(QStringLiteral("apply-update.sh"));
        spec.helperScriptPath = shPath;
        spec.helperScriptContent = QStringLiteral(
            "#!/usr/bin/env bash\n"
            "set -euo pipefail\n"
            "PID=%1\n"
            "PKG=%2\n"
            "TARGET=%3\n"
            "WORK=%4\n"
            "BACKUP=\"${TARGET}.update-bak\"\n"
            "STAGE=\"${WORK}/stage-${PID}\"\n"
            "for _ in $(seq 1 120); do\n"
            "  kill -0 \"$PID\" 2>/dev/null || break\n"
            "  sleep 0.25\n"
            "done\n"
            "rm -rf \"$STAGE\" \"$BACKUP\"\n"
            "mkdir -p \"$STAGE\"\n"
            "ditto -x -k \"$PKG\" \"$STAGE\"\n"
            "NEW_APP=$(find \"$STAGE\" -maxdepth 3 -name 'Quesail.app' -type d | head -n 1)\n"
            "if [[ -z \"$NEW_APP\" ]]; then rm -rf \"$STAGE\"; exit 1; fi\n"
            "mv \"$TARGET\" \"$BACKUP\"\n"
            "if ! mv \"$NEW_APP\" \"$TARGET\"; then\n"
            "  mv \"$BACKUP\" \"$TARGET\"\n"
            "  rm -rf \"$STAGE\"\n"
            "  exit 1\n"
            "fi\n"
            "rm -rf \"$BACKUP\" \"$STAGE\"\n"
            "open -n \"$TARGET\"\n")
            .arg(pidStr, shQuote(pkgInfo.absoluteFilePath()), shQuote(bundlePath), shQuote(cleanWork));
        spec.program = QStringLiteral("/bin/bash");
        spec.arguments = QStringList{shPath};
        return spec;
    }

    if (fmt.endsWith(QLatin1String(".tar.gz"))) {
        const QString appDir = QFileInfo(currentAppPath).isDir()
            ? QFileInfo(currentAppPath).absoluteFilePath()
            : QFileInfo(currentAppPath).absolutePath();
        const QString exePath = QFileInfo(currentAppPath).isFile()
            ? QFileInfo(currentAppPath).absoluteFilePath()
            : QDir(appDir).filePath(QStringLiteral("Quesail"));
        const QString shPath = QDir(cleanWork).filePath(QStringLiteral("apply-update.sh"));
        spec.helperScriptPath = shPath;
        spec.helperScriptContent = QStringLiteral(
            "#!/usr/bin/env bash\n"
            "set -euo pipefail\n"
            "PID=%1\n"
            "PKG=%2\n"
            "TARGET_DIR=%3\n"
            "EXE=%4\n"
            "WORK=%5\n"
            "BACKUP=\"${TARGET_DIR}.update-bak\"\n"
            "STAGE=\"${WORK}/stage-${PID}\"\n"
            "for _ in $(seq 1 120); do\n"
            "  kill -0 \"$PID\" 2>/dev/null || break\n"
            "  sleep 0.25\n"
            "done\n"
            "rm -rf \"$STAGE\" \"$BACKUP\"\n"
            "mkdir -p \"$STAGE\"\n"
            "tar -xzf \"$PKG\" -C \"$STAGE\"\n"
            "NEW_DIR=\"$STAGE\"\n"
            "if [[ -d \"$STAGE/Quesail\" ]]; then NEW_DIR=\"$STAGE/Quesail\"; fi\n"
            "mv \"$TARGET_DIR\" \"$BACKUP\"\n"
            "if ! mv \"$NEW_DIR\" \"$TARGET_DIR\"; then\n"
            "  mv \"$BACKUP\" \"$TARGET_DIR\"\n"
            "  rm -rf \"$STAGE\"\n"
            "  exit 1\n"
            "fi\n"
            "rm -rf \"$BACKUP\" \"$STAGE\"\n"
            "nohup \"$EXE\" >/dev/null 2>&1 &\n")
            .arg(pidStr, shQuote(pkgInfo.absoluteFilePath()), shQuote(appDir), shQuote(exePath), shQuote(cleanWork));
        spec.program = QStringLiteral("/bin/bash");
        spec.arguments = QStringList{shPath};
        return spec;
    }

    if (fmt.endsWith(QLatin1String(".deb"))) {
        spec.requiresElevation = true;
        spec.program = QStringLiteral("pkexec");
        spec.arguments = QStringList{QStringLiteral("apt-get"), QStringLiteral("install"),
                                     QStringLiteral("-y"), pkgInfo.absoluteFilePath()};
        return spec;
    }
    if (fmt.endsWith(QLatin1String(".rpm"))) {
        spec.requiresElevation = true;
        spec.program = QStringLiteral("pkexec");
        spec.arguments = QStringList{QStringLiteral("dnf"), QStringLiteral("install"),
                                     QStringLiteral("-y"), pkgInfo.absoluteFilePath()};
        return spec;
    }
    if (fmt.endsWith(QLatin1String(".pkg"))) {
        spec.requiresElevation = true;
        spec.program = QStringLiteral("/usr/bin/open");
        spec.arguments = QStringList{pkgInfo.absoluteFilePath()};
        return spec;
    }

    spec.error = quesail::trText(QStringLiteral("不支持直接应用的更新包格式：%1")).arg(pkgInfo.fileName());
    return spec;
}

} // namespace quesail

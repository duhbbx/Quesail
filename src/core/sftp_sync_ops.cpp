// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sftp_sync_ops.hpp"

#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <exception>

namespace quesail {
namespace {

QString normalizeRelPath(const QString &raw) {
    QString p = raw.trimmed();
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (p.startsWith(QStringLiteral("./")))
        p = p.mid(2);
    while (p.startsWith(QLatin1Char('/')))
        p = p.mid(1);
    while (p.endsWith(QLatin1Char('/')) && !p.isEmpty())
        p.chop(1);
    if (p == QStringLiteral(".") || p == QStringLiteral(".."))
        return {};
    return p;
}

QString globToRegexPattern(const QString &glob) {
    QString rx;
    rx.reserve(int(glob.size()) * 2 + 4);
    rx.append(QLatin1Char('^'));
    const int n = int(glob.size());
    for (int i = 0; i < n; ++i) {
        const QChar ch = glob.at(i);
        if (ch == QLatin1Char('*')) {
            if (i + 1 < n && glob.at(i + 1) == QLatin1Char('*')) {
                rx.append(QStringLiteral(".*"));
                ++i;
            } else {
                rx.append(QStringLiteral("[^/]*"));
            }
        } else if (ch == QLatin1Char('?')) {
            rx.append(QStringLiteral("[^/]"));
        } else {
            rx.append(QRegularExpression::escape(QString(ch)));
        }
    }
    rx.append(QLatin1Char('$'));
    return rx;
}

bool matchesAnyExclude(const QString &relPath, const QVector<QRegularExpression> &patterns) {
    if (patterns.isEmpty())
        return false;
    const int slash = relPath.lastIndexOf(QLatin1Char('/'));
    const QString baseName = slash >= 0 ? relPath.mid(slash + 1) : relPath;
    for (const auto &rx : patterns) {
        if (rx.match(relPath).hasMatch() || rx.match(baseName).hasMatch())
            return true;
    }
    return false;
}

bool isValidPosixOwnerToken(const QString &token) {
    static const QRegularExpression kValidToken(QStringLiteral("^[A-Za-z0-9._-]+$"));
    return kValidToken.match(token).hasMatch();
}

qint64 jsonInt64(const QJsonValue &v, qint64 fallback = 0) {
    if (!v.isDouble())
        return fallback;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return v.toInteger(fallback);
#else
    return static_cast<qint64>(v.toDouble(static_cast<double>(fallback)));
#endif
}

QString formatDiffReason(qint64 localSize, qint64 remoteSize, qint64 localMtime, qint64 remoteMtime,
                         qint64 toleranceSec) {
    const bool sizeDiff = localSize != remoteSize;
    const bool timeDiff = std::llabs(localMtime - remoteMtime) > toleranceSec;
    if (sizeDiff && timeDiff)
        return QStringLiteral("大小与修改时间不同");
    if (sizeDiff)
        return QStringLiteral("文件大小不同");
    if (timeDiff)
        return QStringLiteral("修改时间不同");
    return QStringLiteral("大小与时间一致");
}

bool hasImageSignature(const QString &lowerName, const QByteArray &data) {
    if (lowerName.endsWith(QStringLiteral(".png")) ||
        lowerName.endsWith(QStringLiteral(".jpg")) ||
        lowerName.endsWith(QStringLiteral(".jpeg")) ||
        lowerName.endsWith(QStringLiteral(".gif")) ||
        lowerName.endsWith(QStringLiteral(".bmp")) ||
        lowerName.endsWith(QStringLiteral(".webp")) ||
        lowerName.endsWith(QStringLiteral(".ico"))) {
        return true;
    }
    if (data.size() >= 8 && data.left(8) == QByteArray("\x89PNG\r\n\x1a\n", 8))
        return true;
    if (data.size() >= 3 && static_cast<unsigned char>(data.at(0)) == 0xFF &&
        static_cast<unsigned char>(data.at(1)) == 0xD8 &&
        static_cast<unsigned char>(data.at(2)) == 0xFF)
        return true;
    if (data.size() >= 6 && (data.left(6) == "GIF87a" || data.left(6) == "GIF89a"))
        return true;
    if (data.size() >= 12 && data.left(4) == "RIFF" && data.mid(8, 4) == "WEBP")
        return true;
    return false;
}

bool parseProcStatCpuLine(const QString &line, quint64 &totalOut, quint64 &idleOut) {
    const QStringList parts = line.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.size() < 5 || parts.at(0) != QStringLiteral("cpu"))
        return false;
    quint64 total = 0;
    quint64 idle = 0;
    for (int i = 1; i < int(parts.size()) && i <= 10; ++i) {
        bool ok = false;
        const quint64 v = parts.at(i).toULongLong(&ok);
        if (!ok)
            return false;
        total += v;
        if (i == 4 || i == 5)
            idle += v;
    }
    if (total == 0)
        return false;
    totalOut = total;
    idleOut = idle;
    return true;
}

bool parseTopCpuLine(const QString &line, double &cpuPercentOut) {
    static const QRegularExpression kTopIdle(
        QStringLiteral("%?Cpu\\(s\\).*?([0-9]+(?:\\.[0-9]+)?)\\s*id"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = kTopIdle.match(line);
    if (!match.hasMatch())
        return false;
    bool ok = false;
    const double idle = match.captured(1).toDouble(&ok);
    if (!ok)
        return false;
    cpuPercentOut = std::clamp(100.0 - idle, 0.0, 100.0);
    return true;
}

} // namespace

QVector<SftpSyncItem> computeSftpSyncDiff(
    const QVector<SftpSyncFileEntry> &localEntries,
    const QVector<SftpSyncFileEntry> &remoteEntries,
    SftpSyncDirection direction,
    bool mirrorDelete,
    const QStringList &excludeGlobs,
    qint64 mtimeToleranceSec,
    bool addOnly) {
    QVector<QRegularExpression> excludePatterns;
    excludePatterns.reserve(int(excludeGlobs.size()));
    for (const auto &rawGlob : excludeGlobs) {
        const QString glob = rawGlob.trimmed();
        if (glob.isEmpty())
            continue;
        excludePatterns.append(QRegularExpression(
            globToRegexPattern(glob),
            QRegularExpression::CaseInsensitiveOption));
    }

    QMap<QString, SftpSyncFileEntry> localMap;
    for (const auto &entry : localEntries) {
        const QString rel = normalizeRelPath(entry.relativePath);
        if (rel.isEmpty() || matchesAnyExclude(rel, excludePatterns))
            continue;
        SftpSyncFileEntry normalized = entry;
        normalized.relativePath = rel;
        localMap.insert(rel, normalized);
    }

    QMap<QString, SftpSyncFileEntry> remoteMap;
    for (const auto &entry : remoteEntries) {
        const QString rel = normalizeRelPath(entry.relativePath);
        if (rel.isEmpty() || matchesAnyExclude(rel, excludePatterns))
            continue;
        SftpSyncFileEntry normalized = entry;
        normalized.relativePath = rel;
        remoteMap.insert(rel, normalized);
    }

    QMap<QString, SftpSyncItem> diff;
    const qint64 tol = qMax<qint64>(0, mtimeToleranceSec);

    for (auto it = localMap.cbegin(); it != localMap.cend(); ++it) {
        const auto &loc = it.value();
        auto rit = remoteMap.constFind(it.key());
        SftpSyncItem item;
        item.relativePath = it.key();
        item.localSize = loc.directory ? 0 : loc.size;
        item.localModified = loc.modifiedEpochSec;
        item.directory = loc.directory;

        if (rit == remoteMap.cend()) {
            if (direction == SftpSyncDirection::LocalToRemote ||
                direction == SftpSyncDirection::Bidirectional) {
                item.action = SftpSyncAction::Upload;
                item.reason = loc.directory ? QStringLiteral("仅本地目录存在")
                                            : QStringLiteral("仅本地存在");
            } else if (mirrorDelete && !addOnly) {
                item.action = SftpSyncAction::DeleteLocal;
                item.reason = QStringLiteral("远端不存在（镜像删除）");
            } else {
                item.action = SftpSyncAction::Skip;
                item.reason = QStringLiteral("仅本地存在，未启用镜像删除");
            }
            diff.insert(it.key(), item);
            continue;
        }

        const auto &rem = rit.value();
        item.remoteSize = rem.directory ? 0 : rem.size;
        item.remoteModified = rem.modifiedEpochSec;
        item.directory = loc.directory && rem.directory;

        if (addOnly) {
            item.action = SftpSyncAction::Skip;
            item.reason = QStringLiteral("仅新增模式，跳过已存在项");
            diff.insert(it.key(), item);
            continue;
        }
        if (loc.directory && rem.directory) {
            item.action = SftpSyncAction::Skip;
            item.reason = QStringLiteral("目录已存在");
            diff.insert(it.key(), item);
            continue;
        }

        const bool sizeDiff = item.localSize != item.remoteSize;
        const bool timeDiff = std::llabs(loc.modifiedEpochSec - rem.modifiedEpochSec) > tol;
        if (!sizeDiff && !timeDiff && loc.directory == rem.directory) {
            item.action = SftpSyncAction::Skip;
            item.reason = QStringLiteral("大小与时间一致");
        } else if (direction == SftpSyncDirection::LocalToRemote) {
            item.action = SftpSyncAction::Upload;
            item.reason = formatDiffReason(item.localSize, item.remoteSize,
                                           loc.modifiedEpochSec, rem.modifiedEpochSec, tol);
        } else if (direction == SftpSyncDirection::RemoteToLocal) {
            item.action = SftpSyncAction::Download;
            item.reason = formatDiffReason(item.localSize, item.remoteSize,
                                           loc.modifiedEpochSec, rem.modifiedEpochSec, tol);
        } else {
            if (loc.modifiedEpochSec > rem.modifiedEpochSec + tol) {
                item.action = SftpSyncAction::Upload;
                item.reason = QStringLiteral("本地版本更新");
            } else if (rem.modifiedEpochSec > loc.modifiedEpochSec + tol) {
                item.action = SftpSyncAction::Download;
                item.reason = QStringLiteral("远端版本更新");
            } else {
                item.action = SftpSyncAction::Upload;
                item.reason = QStringLiteral("大小不同（时间相近，默认上传）");
            }
        }
        diff.insert(it.key(), item);
    }

    for (auto rit = remoteMap.cbegin(); rit != remoteMap.cend(); ++rit) {
        if (localMap.contains(rit.key()))
            continue;
        const auto &rem = rit.value();
        SftpSyncItem item;
        item.relativePath = rit.key();
        item.remoteSize = rem.directory ? 0 : rem.size;
        item.remoteModified = rem.modifiedEpochSec;
        item.directory = rem.directory;

        if (direction == SftpSyncDirection::RemoteToLocal ||
            direction == SftpSyncDirection::Bidirectional) {
            item.action = SftpSyncAction::Download;
            item.reason = rem.directory ? QStringLiteral("仅远端目录存在")
                                        : QStringLiteral("仅远端存在");
        } else if (mirrorDelete && !addOnly) {
            item.action = SftpSyncAction::DeleteRemote;
            item.reason = QStringLiteral("本地不存在（镜像删除）");
        } else {
            item.action = SftpSyncAction::Skip;
            item.reason = QStringLiteral("仅远端存在，未启用镜像删除");
        }
        diff.insert(rit.key(), item);
    }

    QVector<SftpSyncItem> result;
    result.reserve(int(diff.size()));
    for (auto it = diff.cbegin(); it != diff.cend(); ++it)
        result.append(it.value());
    return result;
}

QString sftpSyncActionLabel(SftpSyncAction action) {
    switch (action) {
    case SftpSyncAction::Upload:
        return trText(QStringLiteral("上传"));
    case SftpSyncAction::Download:
        return trText(QStringLiteral("下载"));
    case SftpSyncAction::DeleteRemote:
        return trText(QStringLiteral("删除远端"));
    case SftpSyncAction::DeleteLocal:
        return trText(QStringLiteral("删除本地"));
    case SftpSyncAction::Skip:
        break;
    }
    return trText(QStringLiteral("跳过"));
}

int computeOctalModeInt(const SftpChmodSpec &spec) {
    int mode = 0;
    if (spec.ownerRead)
        mode |= 0400;
    if (spec.ownerWrite)
        mode |= 0200;
    if (spec.ownerExec)
        mode |= 0100;
    if (spec.groupRead)
        mode |= 0040;
    if (spec.groupWrite)
        mode |= 0020;
    if (spec.groupExec)
        mode |= 0010;
    if (spec.otherRead)
        mode |= 0004;
    if (spec.otherWrite)
        mode |= 0002;
    if (spec.otherExec)
        mode |= 0001;
    return mode;
}

QString computeOctalMode(const SftpChmodSpec &spec) {
    return QString::number(computeOctalModeInt(spec), 8).rightJustified(4, QLatin1Char('0'));
}

SftpChmodSpec buildOctalModeFromInt(int mode) {
    const int bits = mode & 0777;
    SftpChmodSpec spec;
    spec.ownerRead = (bits & 0400) != 0;
    spec.ownerWrite = (bits & 0200) != 0;
    spec.ownerExec = (bits & 0100) != 0;
    spec.groupRead = (bits & 0040) != 0;
    spec.groupWrite = (bits & 0020) != 0;
    spec.groupExec = (bits & 0010) != 0;
    spec.otherRead = (bits & 0004) != 0;
    spec.otherWrite = (bits & 0002) != 0;
    spec.otherExec = (bits & 0001) != 0;
    return spec;
}

QString shellSingleQuote(const QString &arg) {
    QString quoted;
    quoted.reserve(int(arg.size()) + 8);
    quoted.append(QLatin1Char('\''));
    for (const QChar ch : arg) {
        if (ch == QLatin1Char('\''))
            quoted.append(QStringLiteral("'\\''"));
        else
            quoted.append(ch);
    }
    quoted.append(QLatin1Char('\''));
    return quoted;
}

QStringList buildChmodChownCommands(const QStringList &paths, const SftpChmodSpec &spec) {
    QStringList quotedPaths;
    quotedPaths.reserve(int(paths.size()));
    for (const QString &raw : paths) {
        if (raw.isEmpty() || raw.contains(QChar(0)))
            continue;
        quotedPaths.append(shellSingleQuote(raw));
    }
    if (quotedPaths.isEmpty())
        return {};

    QStringList commands;
    const QString flag = spec.recursive ? QStringLiteral(" -R") : QString();
    const QString joined = quotedPaths.join(QLatin1Char(' '));
    commands.append(QStringLiteral("chmod%1 %2 %3").arg(flag, computeOctalMode(spec), joined));

    const QString owner = spec.owner.trimmed();
    const QString group = spec.group.trimmed();
    if (!owner.isEmpty() || !group.isEmpty()) {
        const bool ownerOk = owner.isEmpty() || isValidPosixOwnerToken(owner);
        const bool groupOk = group.isEmpty() || isValidPosixOwnerToken(group);
        if (ownerOk && groupOk) {
            QString specStr;
            if (!owner.isEmpty() && !group.isEmpty())
                specStr = owner + QLatin1Char(':') + group;
            else if (!owner.isEmpty())
                specStr = owner;
            else
                specStr = QLatin1Char(':') + group;
            commands.append(QStringLiteral("chown%1 %2 %3").arg(flag, shellSingleQuote(specStr), joined));
        }
    }
    return commands;
}

SftpPreviewKind detectSftpPreviewKind(const QString &fileName, const QByteArray &data) {
    const QString lower = fileName.trimmed().toLower();
    if (hasImageSignature(lower, data))
        return SftpPreviewKind::Image;
    if (data.contains('\0'))
        return SftpPreviewKind::Binary;
    if (lower.endsWith(QStringLiteral(".md")) || lower.endsWith(QStringLiteral(".markdown")))
        return SftpPreviewKind::Markdown;
    if (lower.endsWith(QStringLiteral(".json")))
        return SftpPreviewKind::Json;
    if (!data.isEmpty()) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
        if (err.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray()))
            return SftpPreviewKind::Json;
    }
    const QString decoded = QString::fromUtf8(data);
    if (decoded.toUtf8() != data)
        return SftpPreviewKind::Binary;
    return SftpPreviewKind::Text;
}

QString formatSftpHexDump(const QByteArray &data, int maxBytes, bool *truncated) {
    const int limit = qMax(0, qMin(int(data.size()), maxBytes));
    if (truncated)
        *truncated = int(data.size()) > limit;
    if (limit == 0)
        return {};
    QString out;
    out.reserve(limit * 5);
    for (int offset = 0; offset < limit; offset += 16) {
        out.append(QStringLiteral("%1  ").arg(offset, 8, 16, QLatin1Char('0')));
        QString ascii;
        ascii.reserve(16);
        for (int i = 0; i < 16; ++i) {
            if (i == 8)
                out.append(QLatin1Char(' '));
            if (offset + i < limit) {
                const auto byte = static_cast<unsigned char>(data.at(offset + i));
                out.append(QStringLiteral("%1 ").arg(byte, 2, 16, QLatin1Char('0')));
                ascii.append((byte >= 0x20 && byte <= 0x7E) ? QChar(byte) : QLatin1Char('.'));
            } else {
                out.append(QStringLiteral("   "));
                ascii.append(QLatin1Char(' '));
            }
        }
        out.append(QStringLiteral(" |%1|\n").arg(ascii));
    }
    return out;
}

QString linuxTelemetryProbeCommand() {
    return QStringLiteral(
        "echo '===STAT==='; head -n 1 /proc/stat 2>/dev/null; "
        "echo '===MEMINFO==='; grep -E '^(MemTotal|MemFree|MemAvailable|Buffers|Cached):' /proc/meminfo 2>/dev/null; "
        "echo '===DF==='; df -P -k 2>/dev/null; "
        "echo '===LOADAVG==='; cat /proc/loadavg 2>/dev/null; "
        "echo '===NETDEV==='; cat /proc/net/dev 2>/dev/null; "
        "echo '===DISKSTATS==='; cat /proc/diskstats 2>/dev/null");
}

ServerTelemetrySnapshot parseLinuxTelemetryOutput(
    const QString &output,
    const ServerTelemetrySnapshot *previous,
    double elapsedSec) {
    ServerTelemetrySnapshot snap;
    bool hasCpu = false;
    bool hasMem = false;
    bool hasDisk = false;
    bool hasLoad = false;
    bool hasNet = false;

    double memTotalKb = 0.0;
    double memAvailKb = -1.0;
    double memFreeKb = 0.0;
    double memBuffersKb = 0.0;
    double memCachedKb = 0.0;
    quint64 netRxSum = 0;
    quint64 netTxSum = 0;
    bool hasDiskStats = false;
    quint64 diskReadsSum = 0;
    quint64 diskWritesSum = 0;
    quint64 diskReadSectorsSum = 0;
    quint64 diskWriteSectorsSum = 0;

    static const QRegularExpression kLoadRx(
        QStringLiteral("^([0-9]+(?:\\.[0-9]+)?)\\s+([0-9]+(?:\\.[0-9]+)?)\\s+([0-9]+(?:\\.[0-9]+)?)\\s+[0-9]+/[0-9]+"));
    static const QRegularExpression kMemRx(
        QStringLiteral("^(MemTotal|MemFree|MemAvailable|Buffers|Cached):\\s*([0-9]+)"));
    static const QRegularExpression kWholeDiskRx(
        QStringLiteral("^(?:sd[a-z]+|vd[a-z]+|xvd[a-z]+|hd[a-z]+|nvme[0-9]+n[0-9]+|mmcblk[0-9]+)$"));

    const QStringList lines = output.split(QLatin1Char('\n'));
    QString section;
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith(QStringLiteral("===")) && line.endsWith(QStringLiteral("==="))) {
            section = line;
            continue;
        }

        if (!hasCpu) {
            quint64 total = 0;
            quint64 idle = 0;
            double topCpu = 0.0;
            if (parseProcStatCpuLine(line, total, idle)) {
                snap.rawCpuTotal = total;
                snap.rawCpuIdle = idle;
                if (previous && previous->rawCpuTotal > 0 && total > previous->rawCpuTotal) {
                    const double dTotal = double(total - previous->rawCpuTotal);
                    const double dIdle = double(idle >= previous->rawCpuIdle ? idle - previous->rawCpuIdle : 0);
                    snap.cpuPercent = std::clamp((1.0 - dIdle / dTotal) * 100.0, 0.0, 100.0);
                } else {
                    snap.cpuPercent = std::clamp((1.0 - double(idle) / double(total)) * 100.0, 0.0, 100.0);
                }
                hasCpu = true;
                continue;
            }
            if (parseTopCpuLine(line, topCpu)) {
                snap.cpuPercent = topCpu;
                hasCpu = true;
                continue;
            }
        }

        const auto memMatch = kMemRx.match(line);
        if (memMatch.hasMatch()) {
            const QString key = memMatch.captured(1);
            const double val = memMatch.captured(2).toDouble();
            if (key == QStringLiteral("MemTotal"))
                memTotalKb = val;
            else if (key == QStringLiteral("MemAvailable"))
                memAvailKb = val;
            else if (key == QStringLiteral("MemFree"))
                memFreeKb = val;
            else if (key == QStringLiteral("Buffers"))
                memBuffersKb = val;
            else if (key == QStringLiteral("Cached"))
                memCachedKb = val;
            hasMem = memTotalKb > 0.0;
            continue;
        }

        if (!hasLoad) {
            const auto lm = kLoadRx.match(line);
            if (lm.hasMatch()) {
                snap.load1 = lm.captured(1).toDouble();
                snap.load5 = lm.captured(2).toDouble();
                hasLoad = true;
                continue;
            }
        }

        if (section == QStringLiteral("===DISKSTATS===")) {
            const QStringList parts = line.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() >= 10 && kWholeDiskRx.match(parts.at(2)).hasMatch()) {
                bool okR = false, okRS = false, okW = false, okWS = false;
                const quint64 r = parts.at(3).toULongLong(&okR);
                const quint64 rs = parts.at(5).toULongLong(&okRS);
                const quint64 w = parts.at(7).toULongLong(&okW);
                const quint64 ws = parts.at(9).toULongLong(&okWS);
                if (okR && okRS && okW && okWS) {
                    diskReadsSum += r;
                    diskReadSectorsSum += rs;
                    diskWritesSum += w;
                    diskWriteSectorsSum += ws;
                    hasDiskStats = true;
                }
            }
            continue;
        }

        if ((section == QStringLiteral("===DF===") || !hasDisk) && !line.startsWith(QStringLiteral("Filesystem"))) {
            const QStringList parts = line.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() >= 6 && parts.last().startsWith(QLatin1Char('/'))) {
                const QString fs = parts.at(0);
                const QString mount = parts.last();
                const bool pseudo = (fs == QLatin1String("tmpfs") || fs == QLatin1String("devtmpfs") ||
                                     fs == QLatin1String("overlay") || fs == QLatin1String("squashfs") ||
                                     fs == QLatin1String("proc") || fs == QLatin1String("sysfs"));
                bool okTotal = false;
                bool okUsed = false;
                bool okAvail = false;
                const double totalKb = parts.at(1).toDouble(&okTotal);
                const double usedKb = parts.at(2).toDouble(&okUsed);
                const double availKb = parts.at(3).toDouble(&okAvail);
                if (okTotal && okUsed && totalKb > 0.0) {
                    if (!pseudo || mount == QStringLiteral("/")) {
                        DiskMountUsage m;
                        m.mountPoint = mount;
                        m.totalGb = totalKb / (1024.0 * 1024.0);
                        m.usedGb = usedKb / (1024.0 * 1024.0);
                        m.availGb = okAvail ? (availKb / (1024.0 * 1024.0)) : qMax(0.0, m.totalGb - m.usedGb);
                        m.usedPct = std::clamp((usedKb / totalKb) * 100.0, 0.0, 100.0);
                        snap.diskMounts.push_back(std::move(m));
                    }
                    if (mount == QStringLiteral("/") || !hasDisk) {
                        snap.diskTotalGb = totalKb / (1024.0 * 1024.0);
                        snap.diskUsedGb = usedKb / (1024.0 * 1024.0);
                        hasDisk = true;
                    }
                    continue;
                }
            }
        }

        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon > 0 && !line.startsWith(QStringLiteral("Inter-")) && !line.startsWith(QStringLiteral("face"))) {
            const QString iface = line.left(colon).trimmed();
            if (iface == QStringLiteral("lo")) {
                hasNet = true;
                continue;
            }
            const QStringList counters = line.mid(colon + 1).simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (counters.size() >= 9) {
                bool okRx = false;
                bool okTx = false;
                const quint64 rx = counters.at(0).toULongLong(&okRx);
                const quint64 tx = counters.at(8).toULongLong(&okTx);
                if (okRx && okTx) {
                    netRxSum += rx;
                    netTxSum += tx;
                    hasNet = true;
                }
            }
        }
    }

    if (hasMem && memTotalKb > 0.0) {
        snap.memTotalMb = memTotalKb / 1024.0;
        const double usedKb = memAvailKb >= 0.0
            ? (memTotalKb - memAvailKb)
            : (memTotalKb - memFreeKb - memBuffersKb - memCachedKb);
        snap.memUsedMb = qMax(0.0, usedKb / 1024.0);
    }

    if (hasNet) {
        snap.rawRxBytes = netRxSum;
        snap.rawTxBytes = netTxSum;
        if (previous && elapsedSec > 0.0) {
            if (netRxSum >= previous->rawRxBytes)
                snap.rxBytesPerSec = double(netRxSum - previous->rawRxBytes) / elapsedSec;
            if (netTxSum >= previous->rawTxBytes)
                snap.txBytesPerSec = double(netTxSum - previous->rawTxBytes) / elapsedSec;
        }
    }

    if (hasDiskStats) {
        snap.rawDiskReads = diskReadsSum;
        snap.rawDiskWrites = diskWritesSum;
        snap.rawDiskReadSectors = diskReadSectorsSum;
        snap.rawDiskWriteSectors = diskWriteSectorsSum;
        if (previous && elapsedSec > 0.0 &&
            (previous->rawDiskReads > 0 || previous->rawDiskWrites > 0 ||
             previous->rawDiskReadSectors > 0 || previous->rawDiskWriteSectors > 0)) {
            const quint64 dReads = diskReadsSum >= previous->rawDiskReads ? (diskReadsSum - previous->rawDiskReads) : 0;
            const quint64 dWrites = diskWritesSum >= previous->rawDiskWrites ? (diskWritesSum - previous->rawDiskWrites) : 0;
            const quint64 dReadSec = diskReadSectorsSum >= previous->rawDiskReadSectors ? (diskReadSectorsSum - previous->rawDiskReadSectors) : 0;
            const quint64 dWriteSec = diskWriteSectorsSum >= previous->rawDiskWriteSectors ? (diskWriteSectorsSum - previous->rawDiskWriteSectors) : 0;
            snap.diskIops = double(dReads + dWrites) / elapsedSec;
            snap.diskReadBytesPerSec = double(dReadSec) * 512.0 / elapsedSec;
            snap.diskWriteBytesPerSec = double(dWriteSec) * 512.0 / elapsedSec;
        }
    }

    snap.valid = hasCpu || hasMem || hasDisk || hasLoad || hasNet || hasDiskStats;
    return snap;
}

SshSnippetStore::SshSnippetStore(QString storePath)
    : storePath_(std::move(storePath)) {}

QVector<SshSnippetEntry> SshSnippetStore::load() const {
    if (storePath_.trimmed().isEmpty())
        return {};
    try {
        const auto raw = LocalStore(storePath_).document(QString::fromLatin1(kStoreKey));
        if (!raw || raw->isEmpty())
            return {};
        const QJsonDocument doc = QJsonDocument::fromJson(*raw);
        if (!doc.isArray())
            return {};
        QVector<SshSnippetEntry> out;
        const QJsonArray arr = doc.array();
        out.reserve(int(arr.size()));
        for (const QJsonValue &val : arr) {
            if (!val.isObject())
                continue;
            const QJsonObject obj = val.toObject();
            SshSnippetEntry entry;
            entry.id = obj.value(QStringLiteral("id")).toString();
            entry.title = obj.value(QStringLiteral("title")).toString();
            entry.group = obj.value(QStringLiteral("group")).toString();
            entry.command = obj.value(QStringLiteral("command")).toString();
            entry.description = obj.value(QStringLiteral("description")).toString();
            if (!entry.title.isEmpty() || !entry.command.isEmpty())
                out.append(entry);
        }
        return out;
    } catch (const std::exception &) {
        return {};
    }
}

bool SshSnippetStore::save(const QVector<SshSnippetEntry> &entries, QString *error) const {
    if (storePath_.trimmed().isEmpty()) {
        if (error)
            *error = trText(QStringLiteral("本地存储路径为空"));
        return false;
    }
    try {
        QJsonArray arr;
        for (const auto &entry : entries) {
            QJsonObject obj;
            obj.insert(QStringLiteral("id"),
                       entry.id.trimmed().isEmpty()
                           ? QUuid::createUuid().toString(QUuid::WithoutBraces)
                           : entry.id.trimmed());
            obj.insert(QStringLiteral("title"), entry.title);
            obj.insert(QStringLiteral("group"), entry.group);
            obj.insert(QStringLiteral("command"), entry.command);
            obj.insert(QStringLiteral("description"), entry.description);
            arr.append(obj);
        }
        LocalStore(storePath_).putDocument(
            QString::fromLatin1(kStoreKey),
            QJsonDocument(arr).toJson(QJsonDocument::Compact));
        return true;
    } catch (const std::exception &ex) {
        if (error)
            *error = QString::fromUtf8(ex.what());
        return false;
    }
}

QVector<SshSnippetEntry> SshSnippetStore::upsert(const SshSnippetEntry &entry, QString *error) const {
    auto list = load();
    SshSnippetEntry item = entry;
    if (item.id.trimmed().isEmpty())
        item.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    bool updated = false;
    for (int i = 0; i < int(list.size()); ++i) {
        if (list.at(i).id == item.id) {
            list[i] = item;
            updated = true;
            break;
        }
    }
    if (!updated)
        list.append(item);
    save(list, error);
    return list;
}

QVector<SshSnippetEntry> SshSnippetStore::remove(const QString &id, QString *error) const {
    auto list = load();
    for (int i = int(list.size()) - 1; i >= 0; --i) {
        if (list.at(i).id == id)
            list.removeAt(i);
    }
    save(list, error);
    return list;
}

SftpBookmarkStore::SftpBookmarkStore(QString storePath)
    : storePath_(std::move(storePath)) {}

QVector<SftpBookmarkEntry> SftpBookmarkStore::load(const QString &profileId) const {
    if (storePath_.trimmed().isEmpty())
        return {};
    try {
        const auto raw = LocalStore(storePath_).document(QString::fromLatin1(kStoreKey));
        if (!raw || raw->isEmpty())
            return {};
        const QJsonDocument doc = QJsonDocument::fromJson(*raw);
        if (!doc.isArray())
            return {};
        QVector<SftpBookmarkEntry> out;
        const QJsonArray arr = doc.array();
        for (const QJsonValue &val : arr) {
            if (!val.isObject())
                continue;
            const QJsonObject obj = val.toObject();
            SftpBookmarkEntry entry;
            entry.profileId = obj.value(QStringLiteral("profileId")).toString();
            entry.remotePath = obj.value(QStringLiteral("remotePath")).toString();
            entry.label = obj.value(QStringLiteral("label")).toString();
            if (entry.remotePath.isEmpty())
                continue;
            if (!profileId.isEmpty() && entry.profileId != profileId)
                continue;
            // Ignore any unexpected secret keys that should never be stored.
            out.append(entry);
        }
        return out;
    } catch (const std::exception &) {
        return {};
    }
}

bool SftpBookmarkStore::saveAll(const QVector<SftpBookmarkEntry> &entries, QString *error) const {
    if (storePath_.trimmed().isEmpty()) {
        if (error)
            *error = trText(QStringLiteral("本地存储路径为空"));
        return false;
    }
    try {
        QJsonArray arr;
        for (const auto &entry : entries) {
            if (entry.remotePath.trimmed().isEmpty())
                continue;
            QJsonObject obj;
            obj.insert(QStringLiteral("profileId"), entry.profileId);
            obj.insert(QStringLiteral("remotePath"), entry.remotePath.trimmed());
            obj.insert(QStringLiteral("label"), entry.label.trimmed());
            arr.append(obj);
        }
        LocalStore(storePath_).putDocument(
            QString::fromLatin1(kStoreKey),
            QJsonDocument(arr).toJson(QJsonDocument::Compact));
        return true;
    } catch (const std::exception &ex) {
        if (error)
            *error = QString::fromUtf8(ex.what());
        return false;
    }
}

QVector<SftpBookmarkEntry> SftpBookmarkStore::addBookmark(const SftpBookmarkEntry &entry, QString *error) const {
    auto all = load();
    const QString path = entry.remotePath.trimmed();
    if (path.isEmpty())
        return all;
    bool updated = false;
    for (int i = 0; i < int(all.size()); ++i) {
        if (all.at(i).profileId == entry.profileId && all.at(i).remotePath == path) {
            all[i].label = entry.label.trimmed().isEmpty() ? path : entry.label.trimmed();
            updated = true;
            break;
        }
    }
    if (!updated) {
        SftpBookmarkEntry copy = entry;
        copy.remotePath = path;
        copy.label = entry.label.trimmed().isEmpty() ? path : entry.label.trimmed();
        all.append(copy);
    }
    saveAll(all, error);
    return load(entry.profileId);
}

QVector<SftpBookmarkEntry> SftpBookmarkStore::removeBookmark(const QString &profileId,
                                                             const QString &remotePath,
                                                             QString *error) const {
    auto all = load();
    for (int i = int(all.size()) - 1; i >= 0; --i) {
        if (all.at(i).profileId == profileId && all.at(i).remotePath == remotePath)
            all.removeAt(i);
    }
    saveAll(all, error);
    return load(profileId);
}

} // namespace quesail

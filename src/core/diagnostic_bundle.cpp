#include "quesail/diagnostic_bundle.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/session_sentinel.hpp"

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSysInfo>
#include <QThread>

#ifdef QUESAIL_XLSX_ZLIB
#include <zlib.h>
#endif

#include <array>
#include <limits>

namespace quesail {
namespace {

constexpr quint32 kMaxZipPart = 0xffffff00u;

const char kSymbolicationGuide[] =
    "Quesail Diagnostic Bundle Symbolication Guide\n"
    "=============================================\n"
    "\n"
    "All text files in this archive have been scrubbed of passwords, DSN credentials,\n"
    "bearer tokens, API keys, and PEM private keys before packaging.\n"
    "\n"
    "To symbolicate native crash addresses using archived CI debug symbols:\n"
    "\n"
    "- macOS (.dSYM):\n"
    "    atos -o Quesail.app.dSYM/Contents/Resources/DWARF/quesail -arch arm64 -l <load_addr> <addr>...\n"
    "\n"
    "- Linux (debug symbols / ELF):\n"
    "    llvm-symbolizer -e quesail.debug <addr>...\n"
    "\n"
    "- Windows (.pdb):\n"
    "    cdb -z crash-*.dmp -y <pdb_dir> -c \".ecxr; kb; q\"\n";

quint32 computeCrc32(const QByteArray &bytes) {
    static const auto table = [] {
        std::array<quint32, 256> values{};
        for (quint32 i = 0; i < 256u; ++i) {
            quint32 crc = i;
            for (int j = 0; j < 8; ++j)
                crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
            values[i] = crc;
        }
        return values;
    }();
    quint32 state = 0xffffffffu;
    const int len = int(bytes.size());
    const char *data = bytes.constData();
    for (int i = 0; i < len; ++i)
        state = table[(state ^ static_cast<unsigned char>(data[i])) & 255u] ^ (state >> 8);
    return state ^ 0xffffffffu;
}

#ifdef QUESAIL_XLSX_ZLIB
QByteArray tryDeflate(const QByteArray &input, bool *okOut) {
    *okOut = false;
    if (input.isEmpty() || quint64(input.size()) > quint64(std::numeric_limits<uInt>::max()))
        return input;
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return input;
    QByteArray out;
    out.reserve(qMax(64, int(input.size()) / 2));
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    zs.avail_in = static_cast<uInt>(input.size());
    std::array<char, 32768> chunk{};
    int status = Z_OK;
    do {
        zs.next_out = reinterpret_cast<Bytef *>(chunk.data());
        zs.avail_out = static_cast<uInt>(chunk.size());
        status = deflate(&zs, Z_FINISH);
        if (status == Z_STREAM_ERROR) {
            deflateEnd(&zs);
            return input;
        }
        const int produced = int(chunk.size() - zs.avail_out);
        if (produced > 0)
            out.append(chunk.data(), produced);
    } while (zs.avail_out == 0);
    deflateEnd(&zs);
    if (status != Z_STREAM_END || out.size() >= input.size())
        return input;
    *okOut = true;
    return out;
}
#endif

class SimpleZipWriter {
public:
    explicit SimpleZipWriter(QIODevice &dev) : dev_(dev), out_(&dev_) {
        out_.setByteOrder(QDataStream::LittleEndian);
    }

    bool addEntry(const QByteArray &rawName, const QByteArray &data) {
        if (entries_.size() >= 1000 || quint64(data.size()) >= kMaxZipPart)
            return false;
        const quint32 crc = computeCrc32(data);
        quint16 method = 0;
        QByteArray payload = data;
#ifdef QUESAIL_XLSX_ZLIB
        bool deflated = false;
        const QByteArray compressed = tryDeflate(data, &deflated);
        if (deflated) {
            payload = compressed;
            method = 8;
        }
#endif
        const quint64 offset = quint64(dev_.pos());
        if (offset + quint64(payload.size()) + quint64(rawName.size()) + 128 >= kMaxZipPart)
            return false;

        out_ << quint32(0x04034b50u) // local file header
             << quint16(20)
             << quint16(0x0800u) // UTF-8
             << method
             << quint16(0)
             << quint16(0)
             << crc
             << quint32(payload.size())
             << quint32(data.size())
             << quint16(rawName.size())
             << quint16(0);
        if (dev_.write(rawName) != rawName.size())
            return false;
        if (!payload.isEmpty() && dev_.write(payload) != payload.size())
            return false;

        EntryMeta meta;
        meta.name = rawName;
        meta.crc = crc;
        meta.method = method;
        meta.compressedSize = quint32(payload.size());
        meta.uncompressedSize = quint32(data.size());
        meta.localOffset = quint32(offset);
        entries_.push_back(meta);
        return true;
    }

    bool finish() {
        const quint64 cdStart = quint64(dev_.pos());
        if (cdStart >= kMaxZipPart)
            return false;
        for (const EntryMeta &e : std::as_const(entries_)) {
            out_ << quint32(0x02014b50u) // central directory header
                 << quint16(20)
                 << quint16(20)
                 << quint16(0x0800u)
                 << e.method
                 << quint16(0)
                 << quint16(0)
                 << e.crc
                 << e.compressedSize
                 << e.uncompressedSize
                 << quint16(e.name.size())
                 << quint16(0)
                 << quint16(0)
                 << quint16(0)
                 << quint16(0)
                 << quint32(0)
                 << e.localOffset;
            if (dev_.write(e.name) != e.name.size())
                return false;
        }
        const quint64 cdEnd = quint64(dev_.pos());
        const quint32 cdSize = quint32(cdEnd - cdStart);
        out_ << quint32(0x06054b50u) // end of central directory
             << quint16(0)
             << quint16(0)
             << quint16(entries_.size())
             << quint16(entries_.size())
             << cdSize
             << quint32(cdStart)
             << quint16(0);
        return out_.status() == QDataStream::Ok;
    }

private:
    struct EntryMeta {
        QByteArray name;
        quint32 crc = 0;
        quint16 method = 0;
        quint32 compressedSize = 0;
        quint32 uncompressedSize = 0;
        quint32 localOffset = 0;
    };
    QIODevice &dev_;
    QDataStream out_;
    QVector<EntryMeta> entries_;
};

QByteArray readBoundedTailRaw(const QString &path, qint64 maxBytes, bool *truncated = nullptr) {
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return {};
    const qint64 size = file.size();
    if (size <= 0)
        return {};
    if (truncated)
        *truncated = (size > maxBytes);
    if (size > maxBytes)
        file.seek(size - maxBytes);
    return file.read(maxBytes);
}

QByteArray readBoundedRedactedText(const QString &path, qint64 maxBytes) {
    bool truncated = false;
    const QByteArray raw = readBoundedTailRaw(path, maxBytes, &truncated);
    if (raw.isEmpty())
        return {};
    QString text = scrubDiagnosticText(QString::fromUtf8(raw));
    if (truncated) {
        const QFileInfo fi(path);
        text = QStringLiteral("[truncated to last %1 of %2 bytes]\n").arg(maxBytes).arg(fi.size()) + text;
    }
    return text.toUtf8();
}

} // namespace

QString scrubDiagnosticText(const QString &text) {
    return redactSecrets(text);
}

QString buildIssueMarkdownSummary(const DiagnosticBundleRequest &request) {
    const auto mem = readProcessMemory();
    const auto aggs = aggregateOperationTimings();
    const QString logsDir = request.dataDirectory.isEmpty()
        ? QString()
        : QDir(request.dataDirectory).filePath(QStringLiteral("logs"));
    const auto crashes = logsDir.isEmpty() ? QVector<CrashReportEntry>() : listCrashReports(logsDir, 5);

    QStringList lines;
    lines << QStringLiteral("## Quesail 诊断摘要");
    lines << QString();
    lines << QStringLiteral("- **Version**: %1").arg(request.appVersion.isEmpty() ? QStringLiteral("unknown") : request.appVersion);
    lines << QStringLiteral("- **Qt**: %1").arg(QString::fromLatin1(qVersion()));
    lines << QStringLiteral("- **OS**: %1").arg(QSysInfo::prettyProductName());
    lines << QStringLiteral("- **Arch**: %1").arg(QSysInfo::currentCpuArchitecture());
    lines << QStringLiteral("- **CPU Cores**: %1").arg(QThread::idealThreadCount());
    lines << QStringLiteral("- **Memory**: physical %1 MB / RSS %2 MB / IOSurface %3 MB")
                 .arg(double(mem.physicalBytes) / (1024.0 * 1024.0), 0, 'f', 1)
                 .arg(double(mem.residentBytes) / (1024.0 * 1024.0), 0, 'f', 1)
                 .arg(double(mem.iosurfaceBytes) / (1024.0 * 1024.0), 0, 'f', 1);
    lines << QStringLiteral("- **Generated (UTC)**: %1").arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));

    if (!aggs.isEmpty()) {
        lines << QString();
        lines << QStringLiteral("### Top 5 慢操作");
        lines << QStringLiteral("| 操作 | 次数 | P50 (ms) | P95 (ms) | 最大 (ms) |");
        lines << QStringLiteral("| :--- | ---: | ---: | ---: | ---: |");
        const int limit = qMin(5, int(aggs.size()));
        for (int i = 0; i < limit; ++i) {
            const auto &a = aggs.at(i);
            lines << QStringLiteral("| `%1` | %2 | %3 | %4 | %5 |")
                         .arg(a.operation)
                         .arg(a.count)
                         .arg(a.p50Ms)
                         .arg(a.p95Ms)
                         .arg(a.maxMs);
        }
    }

    if (!crashes.isEmpty()) {
        lines << QString();
        lines << QStringLiteral("### 最近崩溃报告");
        for (const auto &c : crashes) {
            lines << QStringLiteral("- `%1` (%2, %3 bytes)")
                         .arg(c.fileName,
                              c.modifiedUtc.toString(Qt::ISODate),
                              QString::number(c.sizeBytes));
        }
    }

    if (!request.uiSmoothnessReport.trimmed().isEmpty()) {
        lines << QString();
        lines << QStringLiteral("### 界面流畅度摘要");
        lines << QStringLiteral("```");
        lines << scrubDiagnosticText(request.uiSmoothnessReport.trimmed()).left(2048);
        lines << QStringLiteral("```");
    }

    return scrubDiagnosticText(lines.join(QLatin1Char('\n'))) + QLatin1Char('\n');
}

DiagnosticBundleResult exportDiagnosticBundle(const DiagnosticBundleRequest &request) {
    DiagnosticBundleResult result;
    if (request.outputZipPath.trimmed().isEmpty()) {
        result.error = QStringLiteral("输出路径为空");
        return result;
    }

    flushAppLogger();

    const QFileInfo outInfo(request.outputZipPath);
    QDir().mkpath(outInfo.absolutePath());

    QSaveFile saveFile(request.outputZipPath);
    if (!saveFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        result.error = saveFile.errorString().isEmpty()
            ? QStringLiteral("无法创建诊断包文件")
            : saveFile.errorString();
        return result;
    }

    SimpleZipWriter zip(saveFile);
    const auto addText = [&](const QString &entryName, const QString &text) {
        const QByteArray payload = scrubDiagnosticText(text).toUtf8();
        if (zip.addEntry(entryName.toUtf8(), payload))
            result.includedEntries.push_back(entryName);
    };
    const auto addBytes = [&](const QString &entryName, const QByteArray &payload) {
        if (!payload.isEmpty() && zip.addEntry(entryName.toUtf8(), payload))
            result.includedEntries.push_back(entryName);
    };

    const qint64 maxBytes = qMax<qint64>(1024, request.maxFileBytes);
    const qint64 maxDumpBytes = qMax<qint64>(1024, request.maxMinidumpBytes);

    // 1. Manifest & summaries
    QJsonObject manifest;
    manifest.insert(QStringLiteral("generatedAtUtc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    manifest.insert(QStringLiteral("appVersion"), request.appVersion.isEmpty() ? QStringLiteral("unknown") : request.appVersion);
    manifest.insert(QStringLiteral("qtVersion"), QString::fromLatin1(qVersion()));
    manifest.insert(QStringLiteral("os"), QSysInfo::prettyProductName());
    manifest.insert(QStringLiteral("arch"), QSysInfo::currentCpuArchitecture());
    manifest.insert(QStringLiteral("cpuThreads"), QThread::idealThreadCount());
    manifest.insert(QStringLiteral("redacted"), true);
    if (!request.workspaceSummaryJson.trimmed().isEmpty()) {
        const QJsonDocument wsDoc = QJsonDocument::fromJson(request.workspaceSummaryJson.toUtf8());
        if (wsDoc.isObject())
            manifest.insert(QStringLiteral("workspace"), wsDoc.object());
    }
    addBytes(QStringLiteral("manifest.json"),
             scrubDiagnosticText(QString::fromUtf8(QJsonDocument(manifest).toJson(QJsonDocument::Indented))).toUtf8());

    result.issueMarkdownSummary = buildIssueMarkdownSummary(request);
    addBytes(QStringLiteral("ISSUE_SUMMARY.md"), result.issueMarkdownSummary.toUtf8());
    addBytes(QStringLiteral("SYMBOLICATION_GUIDE.txt"), QByteArray(kSymbolicationGuide));

    // 2. Perf & smoothness snapshots
    if (!request.uiSmoothnessReport.trimmed().isEmpty())
        addText(QStringLiteral("perf/ui-smoothness.txt"), request.uiSmoothnessReport);
    if (!request.startupReport.trimmed().isEmpty())
        addText(QStringLiteral("perf/startup-timing.txt"), request.startupReport);
    const QString timeline = resourceTimelineJson(300);
    if (!timeline.isEmpty())
        addText(QStringLiteral("perf/resource-timeline.json"), timeline);

    const auto opSnap = operationLogSnapshot();
    if (!opSnap.text.isEmpty())
        addText(QStringLiteral("perf/operation-timing.log"), QString::fromUtf8(opSnap.text));

    const auto breadcrumbs = recentBreadcrumbs(128);
    if (!breadcrumbs.isEmpty()) {
        QJsonArray arr;
        for (const auto &b : breadcrumbs) {
            QJsonObject item;
            item.insert(QStringLiteral("timestampUtc"), b.timestampUtc);
            item.insert(QStringLiteral("thread"), b.thread);
            item.insert(QStringLiteral("category"), b.category);
            item.insert(QStringLiteral("action"), b.action);
            item.insert(QStringLiteral("detail"), b.detail);
            arr.append(item);
        }
        addBytes(QStringLiteral("perf/breadcrumbs.json"),
                 scrubDiagnosticText(QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented))).toUtf8());
    }

    const auto metaTrace = recentMetadataTraceEvents(128);
    if (!metaTrace.isEmpty())
        addText(QStringLiteral("metadata/metadata-trace.log"), metaTrace.join(QLatin1Char('\n')) + QLatin1Char('\n'));

    // 3. Files from dataDirectory
    if (!request.dataDirectory.trimmed().isEmpty()) {
        const QDir dataDir(request.dataDirectory);
        const QDir logsDir(dataDir.filePath(QStringLiteral("logs")));

        // App logs
        for (const QString &name : QStringList{QStringLiteral("quesail.log"), QStringLiteral("quesail.log.1")}) {
            const QString p = logsDir.filePath(name);
            if (QFileInfo::exists(p))
                addBytes(QStringLiteral("logs/") + name, readBoundedRedactedText(p, maxBytes));
        }
        const QString opLogPath = dataDir.filePath(QStringLiteral("operation-timing.log"));
        if (QFileInfo::exists(opLogPath) && !result.includedEntries.contains(QStringLiteral("perf/operation-timing.log")))
            addBytes(QStringLiteral("perf/operation-timing.log"), readBoundedRedactedText(opLogPath, maxBytes));
        const QString startupLogPath = dataDir.filePath(QStringLiteral("startup.log"));
        if (QFileInfo::exists(startupLogPath) && !result.includedEntries.contains(QStringLiteral("perf/startup-timing.txt")))
            addBytes(QStringLiteral("perf/startup-timing.txt"), readBoundedRedactedText(startupLogPath, maxBytes));

        // Session sentinel
        const QString sentinel = sessionSentinelPath(request.dataDirectory);
        if (QFileInfo::exists(sentinel))
            addBytes(QStringLiteral("crashes/session-sentinel.json"), readBoundedRedactedText(sentinel, maxBytes));

        // Stall captures (newest 20)
        const QDir stallsDir(logsDir.filePath(QStringLiteral("stalls")));
        if (stallsDir.exists()) {
            const QFileInfoList stallFiles = stallsDir.entryInfoList(
                QStringList{QStringLiteral("*.json"), QStringLiteral("*.jsonl")},
                QDir::Files, QDir::Time);
            const int limit = qMin(20, int(stallFiles.size()));
            for (int i = 0; i < limit; ++i) {
                const auto &fi = stallFiles.at(i);
                addBytes(QStringLiteral("stalls/") + fi.fileName(),
                         readBoundedRedactedText(fi.absoluteFilePath(), maxBytes));
            }
        }

        // Crash reports & minidumps
        const auto crashes = listCrashReports(logsDir.absolutePath(), 15);
        for (const auto &c : crashes) {
            if (c.isMinidump) {
                const QByteArray raw = readBoundedTailRaw(c.path, maxDumpBytes);
                addBytes(QStringLiteral("crashes/") + c.fileName, raw);
            } else {
                addBytes(QStringLiteral("crashes/") + c.fileName,
                         readBoundedRedactedText(c.path, maxBytes));
            }
        }
    }

    if (!zip.finish() || !saveFile.commit()) {
        saveFile.cancelWriting();
        result.error = saveFile.errorString().isEmpty()
            ? QStringLiteral("写入诊断包压缩文件失败")
            : saveFile.errorString();
        return result;
    }

    QFile::setPermissions(request.outputZipPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    result.ok = true;
    result.outputPath = request.outputZipPath;
    return result;
}

} // namespace quesail

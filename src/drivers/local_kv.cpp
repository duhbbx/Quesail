// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "local_kv.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_kv_reader.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <cstring>
#include <stdexcept>

namespace quesail {
namespace {

inline quint32 readLe32(const uchar *p) {
    return quint32(p[0]) | (quint32(p[1]) << 8) | (quint32(p[2]) << 16) | (quint32(p[3]) << 24);
}
inline quint64 readLe64(const uchar *p) {
    return quint64(readLe32(p)) | (quint64(readLe32(p + 4)) << 32);
}

QString resolveKvPath(const ConnectionProfile &profile) {
    const QString db = profile.database.trimmed();
    return db.isEmpty() ? profile.host.trimmed() : db;
}

class LocalKvDatabase final : public Database {
public:
    explicit LocalKvDatabase(const ConnectionProfile &profile)
        : kind_(profile.driver), path_(resolveKvPath(profile)) {
        if (path_.isEmpty())
            throw std::runtime_error("请输入本地 KV 数据库文件或目录路径");
        if (!QFileInfo::exists(path_))
            throw std::runtime_error(quesail::trText(QStringLiteral("路径不存在：%1")).arg(path_).toStdString());

        if (kind_ == DatabaseKind::Lmdb) {
            const auto meta = inspectLmdbMetaFile(path_);
            if (!meta.valid) throw std::runtime_error(meta.error.toStdString());
            version_ = QStringLiteral("LMDB v%1 (tx=%2)").arg(meta.version).arg(meta.txId);
        } else if (kind_ == DatabaseKind::BadgerDb) {
            const auto bd = inspectBadgerDirectory(path_);
            if (!bd.valid) throw std::runtime_error(bd.error.toStdString());
            version_ = QStringLiteral("BadgerDB (%1 sst, %2 vlog)").arg(bd.sstCount).arg(bd.vlogCount);
        } else {
            const auto info = inspectLocalKvStore(path_);
            if (!info.ok) throw std::runtime_error(info.error.toStdString());
            version_ = QStringLiteral("%1 (read-only)").arg(localKvFormatName(info.format));
        }
    }

    QString serverVersion() override { return version_; }
    bool healthy() const override { return QFileInfo::exists(path_); }

    QStringList tables() override {
        if (kind_ == DatabaseKind::Lmdb) return QStringList{QStringLiteral("main")};
        if (kind_ == DatabaseKind::BadgerDb) return QStringList{QStringLiteral("sst_files")};
        QString err;
        const auto buckets = listLocalKvBuckets(path_, &err);
        QStringList out;
        for (const auto &b : buckets) out << (b.fullPath.isEmpty() ? b.name : b.fullPath);
        if (out.isEmpty()) out << QStringLiteral("default");
        return out;
    }

    QueryResult execute(const QString &raw, QueryLimits limits, const Cancellation &cancel) override {
        Q_UNUSED(cancel);
        if (kind_ == DatabaseKind::Lmdb) return executeLmdb(raw.trimmed(), limits);
        if (kind_ == DatabaseKind::BadgerDb) return executeBadger(raw.trimmed(), limits);
        return executeBoltLevelRocks(raw.trimmed(), limits);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        Q_UNUSED(cancel);
        CatalogResult out;
        if (parent.kind == QLatin1String("connection")) {
            for (const QString &t : tables()) {
                CatalogNode n = parent;
                n.kind = QStringLiteral("table");
                n.object = n.name = t;
                n.expandable = false;
                out.nodes.append(std::move(n));
            }
        }
        return out;
    }

private:
    DatabaseKind kind_;
    QString path_;
    QString version_;

    QueryResult executeBoltLevelRocks(const QString &cmd, const QueryLimits &limits) {
        QueryResult r;
        QString op = cmd.toUpper();
        QString prefix;
        QString bucket;
        if (cmd.startsWith(QLatin1Char('{'))) {
            const auto obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
            op = obj.value(QStringLiteral("operation")).toString().toUpper();
            prefix = obj.value(QStringLiteral("prefix")).toString(obj.value(QStringLiteral("key")).toString());
            bucket = obj.value(QStringLiteral("bucket")).toString();
        } else if (op.startsWith(QStringLiteral("KEYS "))) {
            op = QStringLiteral("KEYS");
            prefix = cmd.mid(5).trimmed();
        } else if (op.startsWith(QStringLiteral("GET "))) {
            op = QStringLiteral("GET");
            prefix = cmd.mid(4).trimmed();
        }

        if (op == QLatin1String("STATS")) {
            const auto info = inspectLocalKvStore(path_);
            r.columns = QStringList{QStringLiteral("property"), QStringLiteral("value")};
            r.rows.append(QVector<QVariant>{QStringLiteral("format"), localKvFormatName(info.format)});
            r.rows.append(QVector<QVariant>{QStringLiteral("size_bytes"), info.sizeBytes});
            r.rows.append(QVector<QVariant>{QStringLiteral("page_size"), info.pageSize});
            r.rows.append(QVector<QVariant>{QStringLiteral("tx_id"), info.txId});
            r.rows.append(QVector<QVariant>{QStringLiteral("table_files"), info.tableFileCount});
            r.rows.append(QVector<QVariant>{QStringLiteral("wal_files"), info.walFileCount});
            return r;
        }
        if (op == QLatin1String("BUCKETS")) {
            QString err;
            const auto buckets = listLocalKvBuckets(path_, &err);
            if (!err.isEmpty()) { r.error = err; return r; }
            r.columns = QStringList{QStringLiteral("bucket"), QStringLiteral("estimated_keys")};
            for (const auto &b : buckets)
                r.rows.append(QVector<QVariant>{b.fullPath.isEmpty() ? b.name : b.fullPath, b.estimatedKeys});
            return r;
        }

        LocalKvScanOptions opts;
        opts.bucketPath = bucket;
        opts.prefix = prefix.toUtf8();
        opts.limit = qBound(1, limits.maxRows, 1000);
        opts.maxValueBytes = qBound(256, limits.maxCellBytes, 512 * 1024);
        const auto scan = scanLocalKvEntries(path_, opts);
        if (!scan.ok) { r.error = scan.error; return r; }
        r.columns = QStringList{QStringLiteral("key"), QStringLiteral("value"), QStringLiteral("source"), QStringLiteral("sequence")};
        for (const auto &e : scan.entries) {
            r.rows.append(QVector<QVariant>{e.keyText, e.valuePreview, e.source, e.sequence});
            if (e.truncated) r.cellTruncated = true;
        }
        r.truncated = scan.hasMore;
        return r;
    }

    QueryResult executeLmdb(const QString &cmd, const QueryLimits &limits) {
        QueryResult r;
        const auto meta = inspectLmdbMetaFile(path_);
        if (!meta.valid) { r.error = meta.error; return r; }
        if (cmd.compare(QStringLiteral("STATS"), Qt::CaseInsensitive) == 0 || cmd.isEmpty()) {
            r.columns = QStringList{QStringLiteral("property"), QStringLiteral("value")};
            r.rows.append(QVector<QVariant>{QStringLiteral("version"), meta.version});
            r.rows.append(QVector<QVariant>{QStringLiteral("map_size"), meta.mapSize});
            r.rows.append(QVector<QVariant>{QStringLiteral("last_page_no"), meta.lastPageNo});
            r.rows.append(QVector<QVariant>{QStringLiteral("tx_id"), meta.txId});
            return r;
        }
        const QString dumpBin = QStandardPaths::findExecutable(QStringLiteral("mdb_dump"));
        if (dumpBin.isEmpty()) {
            r.error = quesail::trText(QStringLiteral("LMDB 元数据已校验成功；如需导出键值内容请安装 mdb_dump 工具"));
            return r;
        }
        const QString dirPath = QFileInfo(path_).isDir() ? path_ : QFileInfo(path_).absolutePath();
        QProcess proc;
        proc.start(dumpBin, QStringList{QStringLiteral("-p"), dirPath});
        if (!proc.waitForFinished(8000)) { proc.kill(); r.error = QStringLiteral("mdb_dump 超时"); return r; }
        const QStringList lines = QString::fromUtf8(proc.readAllStandardOutput()).split(QLatin1Char('\n'));
        r.columns = QStringList{QStringLiteral("key"), QStringLiteral("value")};
        bool inData = false;
        const int maxRows = qMax(1, limits.maxRows);
        for (int i = 0; i < int(lines.size()); ++i) {
            const QString line = lines.at(i);
            if (line == QLatin1String("HEADER=END")) { inData = true; continue; }
            if (line == QLatin1String("DATA=END")) break;
            if (!inData || !line.startsWith(QLatin1Char(' '))) continue;
            const QString k = line.mid(1);
            const QString v = (i + 1 < int(lines.size()) && lines.at(i + 1).startsWith(QLatin1Char(' ')))
                ? lines.at(++i).mid(1) : QString{};
            if (int(r.rows.size()) < maxRows) r.rows.append(QVector<QVariant>{k, v});
            else { r.truncated = true; break; }
        }
        return r;
    }

    QueryResult executeBadger(const QString &cmd, const QueryLimits &limits) {
        Q_UNUSED(cmd);
        QueryResult r;
        const QDir dir(path_);
        const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.sst"), QStringLiteral("*.vlog"), QStringLiteral("MANIFEST")}, QDir::Files);
        r.columns = QStringList{QStringLiteral("file"), QStringLiteral("kind"), QStringLiteral("size_bytes")};
        const int cap = qMin(int(files.size()), qMax(1, limits.maxRows));
        for (int i = 0; i < cap; ++i) {
            const auto &fi = files.at(i);
            const QString kind = fi.fileName() == QLatin1String("MANIFEST") ? QStringLiteral("manifest") : fi.suffix().toUpper();
            r.rows.append(QVector<QVariant>{fi.fileName(), kind, fi.size()});
        }
        r.truncated = int(files.size()) > cap;
        return r;
    }
};

} // namespace

LmdbMetaSummary inspectLmdbMetaFile(const QString &path) {
    LmdbMetaSummary out;
    QString filePath = path;
    if (QFileInfo(path).isDir())
        filePath = QDir(path).filePath(QStringLiteral("data.mdb"));
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        out.error = quesail::trText(QStringLiteral("无法打开 LMDB 文件：%1")).arg(filePath);
        return out;
    }
    const QByteArray head = f.read(128);
    if (head.size() < 64) {
        out.error = QStringLiteral("LMDB 文件过小或已损坏");
        return out;
    }
    const auto *p = reinterpret_cast<const uchar *>(head.constData());
    // LMDB page header is 16 bytes; mm_magic (0xBEEFC0DE) sits at offset 16.
    const quint32 magic = readLe32(p + 16);
    if (magic != 0xBEEFC0DEu) {
        out.error = QStringLiteral("非有效的 LMDB data.mdb 文件（magic 不匹配）");
        return out;
    }
    out.valid = true;
    out.magic = magic;
    out.version = readLe32(p + 20);
    out.mapSize = readLe64(p + 32);
    out.lastPageNo = readLe64(p + 40);
    out.txId = readLe64(p + 48);
    return out;
}

BadgerDirSummary inspectBadgerDirectory(const QString &path) {
    BadgerDirSummary out;
    const QFileInfo fi(path);
    if (!fi.isDir()) {
        out.error = QStringLiteral("BadgerDB 需要目录路径");
        return out;
    }
    const QDir dir(path);
    out.hasManifest = QFileInfo::exists(dir.filePath(QStringLiteral("MANIFEST")));
    const auto ssts = dir.entryInfoList(QStringList{QStringLiteral("*.sst")}, QDir::Files);
    const auto vlogs = dir.entryInfoList(QStringList{QStringLiteral("*.vlog")}, QDir::Files);
    out.sstCount = int(ssts.size());
    out.vlogCount = int(vlogs.size());
    for (const auto &s : ssts) out.totalBytes += s.size();
    for (const auto &v : vlogs) out.totalBytes += v.size();
    if (!out.hasManifest && out.sstCount == 0 && out.vlogCount == 0) {
        out.error = QStringLiteral("目录中未检测到 BadgerDB MANIFEST / .sst / .vlog 文件");
        return out;
    }
    out.valid = true;
    return out;
}

std::unique_ptr<Database> connectLocalKv(const ConnectionProfile &profile) {
    return std::make_unique<LocalKvDatabase>(profile);
}

} // namespace quesail

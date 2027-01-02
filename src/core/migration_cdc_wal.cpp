// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_cdc.hpp"

#include "quesail/json_integer.hpp"

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutexLocker>
#include <algorithm>
#include <cstdint>

namespace quesail {
namespace {

constexpr std::uint32_t kWalMagic = 0x51434443U; // "QCDC"
constexpr std::uint32_t kMaxFrameBytes = 16 * 1024 * 1024;

QByteArray encodeEventJson(const CdcRawEvent &ev) {
    QJsonObject o;
    o.insert(QStringLiteral("op"), int(ev.op));
    o.insert(QStringLiteral("schema"), ev.schema);
    o.insert(QStringLiteral("table"), ev.table);
    o.insert(QStringLiteral("columns"), QJsonArray::fromStringList(ev.columns));
    o.insert(QStringLiteral("pkColumns"), QJsonArray::fromStringList(ev.pkColumns));
    o.insert(QStringLiteral("ddlSql"), ev.ddlSql);
    o.insert(QStringLiteral("commitTimeMs"), static_cast<double>(ev.commitTimeMs));

    QJsonArray beforeArr;
    for (int i = 0; i < int(ev.beforeValues.size()); ++i)
        beforeArr.append(QJsonValue::fromVariant(ev.beforeValues.at(i)));
    o.insert(QStringLiteral("before"), beforeArr);

    QJsonArray afterArr;
    for (int i = 0; i < int(ev.afterValues.size()); ++i)
        afterArr.append(QJsonValue::fromVariant(ev.afterValues.at(i)));
    o.insert(QStringLiteral("after"), afterArr);

    QJsonObject cur;
    cur.insert(QStringLiteral("engine"), ev.cursor.engine);
    cur.insert(QStringLiteral("position"), ev.cursor.position);
    cur.insert(QStringLiteral("tieBreakerPk"), ev.cursor.tieBreakerPk);
    cur.insert(QStringLiteral("sequence"), static_cast<double>(ev.cursor.sequence));
    o.insert(QStringLiteral("cursor"), cur);

    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

bool decodeEventJson(const QByteArray &payload, CdcRawEvent &out) {
    const QJsonDocument doc = QJsonDocument::fromJson(payload);
    if (!doc.isObject())
        return false;
    const QJsonObject o = doc.object();
    out.op = static_cast<CdcOpKind>(int(jsonInteger(o.value(QLatin1String("op")), 0)));
    out.schema = o.value(QLatin1String("schema")).toString();
    out.table = o.value(QLatin1String("table")).toString();
    out.ddlSql = o.value(QLatin1String("ddlSql")).toString();
    out.commitTimeMs = jsonInteger(o.value(QLatin1String("commitTimeMs")), 0);
    out.columns.clear();
    for (const auto &v : o.value(QLatin1String("columns")).toArray())
        out.columns.append(v.toString());
    out.pkColumns.clear();
    for (const auto &v : o.value(QLatin1String("pkColumns")).toArray())
        out.pkColumns.append(v.toString());
    out.beforeValues.clear();
    for (const auto &v : o.value(QLatin1String("before")).toArray())
        out.beforeValues.append(v.isNull() ? QVariant{} : v.toVariant());
    out.afterValues.clear();
    for (const auto &v : o.value(QLatin1String("after")).toArray())
        out.afterValues.append(v.isNull() ? QVariant{} : v.toVariant());
    const QJsonObject cur = o.value(QLatin1String("cursor")).toObject();
    out.cursor.engine = cur.value(QLatin1String("engine")).toString();
    out.cursor.position = cur.value(QLatin1String("position")).toString();
    out.cursor.tieBreakerPk = cur.value(QLatin1String("tieBreakerPk")).toString();
    out.cursor.sequence = jsonInteger(cur.value(QLatin1String("sequence")), 0);
    return true;
}

void writeU32Le(QByteArray &buf, std::uint32_t v) {
    buf.append(char(v & 0xFFU));
    buf.append(char((v >> 8) & 0xFFU));
    buf.append(char((v >> 16) & 0xFFU));
    buf.append(char((v >> 24) & 0xFFU));
}

std::uint32_t readU32Le(const char *p) {
    return std::uint32_t(static_cast<unsigned char>(p[0])) |
           (std::uint32_t(static_cast<unsigned char>(p[1])) << 8) |
           (std::uint32_t(static_cast<unsigned char>(p[2])) << 16) |
           (std::uint32_t(static_cast<unsigned char>(p[3])) << 24);
}

void writeU64Le(QByteArray &buf, std::uint64_t v) {
    writeU32Le(buf, std::uint32_t(v & 0xFFFFFFFFULL));
    writeU32Le(buf, std::uint32_t((v >> 32) & 0xFFFFFFFFULL));
}

std::uint64_t readU64Le(const char *p) {
    return std::uint64_t(readU32Le(p)) | (std::uint64_t(readU32Le(p + 4)) << 32);
}

} // namespace

CdcWalLog::CdcWalLog(const QString &dirPath, qint64 maxSegmentBytes)
    : dirPath_(dirPath),
      maxSegmentBytes_(qMax<qint64>(4096, maxSegmentBytes)) {}

std::uint32_t CdcWalLog::crc32(const QByteArray &data) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (int i = 0; i < int(data.size()); ++i) {
        crc ^= static_cast<unsigned char>(data.at(i));
        for (int b = 0; b < 8; ++b)
            crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320U) : (crc >> 1);
    }
    return ~crc;
}

QString CdcWalLog::segmentFilePath(int segmentIndex) const {
    return QDir(dirPath_).filePath(QStringLiteral("cdc-%1.wal").arg(segmentIndex, 6, 10, QLatin1Char('0')));
}

QVector<int> CdcWalLog::listSegmentIndicesLocked() const {
    QVector<int> indices;
    const QDir dir(dirPath_);
    const QStringList files = dir.entryList(QStringList{QStringLiteral("cdc-*.wal")}, QDir::Files, QDir::Name);
    for (int i = 0; i < int(files.size()); ++i) {
        const QString f = files.at(i);
        const QString num = f.mid(4, int(f.size()) - 8);
        bool ok = false;
        const int idx = num.toInt(&ok);
        if (ok && idx >= 0)
            indices.push_back(idx);
    }
    std::sort(indices.begin(), indices.end());
    return indices;
}

bool CdcWalLog::open(QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (dirPath_.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("CDC WAL 目录不能为空。");
        return false;
    }
    if (!QDir().mkpath(dirPath_)) {
        if (errorOut) *errorOut = QStringLiteral("无法创建 CDC WAL 目录。");
        return false;
    }
    const QVector<int> segs = listSegmentIndicesLocked();
    if (segs.isEmpty()) {
        currentSegment_ = 0;
        currentSegmentBytes_ = 0;
        nextSequence_ = 1;
        return true;
    }
    currentSegment_ = segs.last();
    qint64 maxSeq = 0;
    for (int si = 0; si < int(segs.size()); ++si) {
        QFile file(segmentFilePath(segs.at(si)));
        if (!file.open(QIODevice::ReadOnly))
            continue;
        if (segs.at(si) == currentSegment_)
            currentSegmentBytes_ = file.size();
        while (!file.atEnd()) {
            const QByteArray header = file.read(20);
            if (int(header.size()) < 20)
                break;
            const char *h = header.constData();
            if (readU32Le(h) != kWalMagic)
                break;
            const std::uint64_t seq = readU64Le(h + 4);
            const std::uint32_t len = readU32Le(h + 12);
            if (len > kMaxFrameBytes)
                break;
            const QByteArray payload = file.read(qint64(len));
            if (std::uint32_t(payload.size()) != len)
                break;
            if (qint64(seq) > maxSeq)
                maxSeq = qint64(seq);
        }
    }
    nextSequence_ = maxSeq + 1;
    return true;
}

bool CdcWalLog::ensureCurrentSegmentLocked(QString *errorOut) {
    if (currentSegmentBytes_ >= maxSegmentBytes_) {
        ++currentSegment_;
        currentSegmentBytes_ = 0;
    }
    Q_UNUSED(errorOut);
    return true;
}

bool CdcWalLog::append(const CdcRawEvent &event, QString *errorOut) {
    QVector<CdcRawEvent> single;
    single.push_back(event);
    return appendBatch(single, errorOut);
}

bool CdcWalLog::appendBatch(const QVector<CdcRawEvent> &events, QString *errorOut) {
    if (events.isEmpty())
        return true;
    QMutexLocker lock(&mutex_);
    for (int i = 0; i < int(events.size()); ++i) {
        ensureCurrentSegmentLocked(errorOut);
        CdcRawEvent ev = events.at(i);
        if (ev.cursor.sequence <= 0)
            ev.cursor.sequence = nextSequence_;
        if (ev.cursor.sequence >= nextSequence_)
            nextSequence_ = ev.cursor.sequence + 1;

        const QByteArray payload = encodeEventJson(ev);
        const std::uint32_t checksum = crc32(payload);
        QByteArray frame;
        frame.reserve(20 + int(payload.size()));
        writeU32Le(frame, kWalMagic);
        writeU64Le(frame, std::uint64_t(ev.cursor.sequence));
        writeU32Le(frame, std::uint32_t(payload.size()));
        writeU32Le(frame, checksum);
        frame.append(payload);

        QFile file(segmentFilePath(currentSegment_));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
            if (errorOut) *errorOut = file.errorString();
            return false;
        }
        const qint64 written = file.write(frame);
        file.flush();
        if (written != qint64(frame.size())) {
            if (errorOut) *errorOut = QStringLiteral("CDC WAL 写入不完整。");
            return false;
        }
        currentSegmentBytes_ += written;
    }
    return true;
}

QVector<CdcRawEvent> CdcWalLog::readFrom(qint64 afterSequence,
                                         int maxEvents,
                                         int *corruptedSkippedOut,
                                         QString *errorOut) const {
    QMutexLocker lock(&mutex_);
    QVector<CdcRawEvent> out;
    if (corruptedSkippedOut) *corruptedSkippedOut = 0;
    const QVector<int> segs = listSegmentIndicesLocked();
    const int limit = qMax(1, maxEvents);

    for (int si = 0; si < int(segs.size()) && int(out.size()) < limit; ++si) {
        QFile file(segmentFilePath(segs.at(si)));
        if (!file.open(QIODevice::ReadOnly)) {
            if (errorOut) *errorOut = file.errorString();
            continue;
        }
        while (!file.atEnd() && int(out.size()) < limit) {
            const QByteArray header = file.read(20);
            if (int(header.size()) < 20) {
                if (corruptedSkippedOut && !header.isEmpty()) ++(*corruptedSkippedOut);
                break;
            }
            const char *h = header.constData();
            if (readU32Le(h) != kWalMagic) {
                if (corruptedSkippedOut) ++(*corruptedSkippedOut);
                break;
            }
            const std::uint64_t seq = readU64Le(h + 4);
            const std::uint32_t len = readU32Le(h + 12);
            const std::uint32_t expectedCrc = readU32Le(h + 16);
            if (len > kMaxFrameBytes) {
                if (corruptedSkippedOut) ++(*corruptedSkippedOut);
                break;
            }
            const QByteArray payload = file.read(qint64(len));
            if (std::uint32_t(payload.size()) != len) {
                if (corruptedSkippedOut) ++(*corruptedSkippedOut);
                break;
            }
            if (crc32(payload) != expectedCrc) {
                if (corruptedSkippedOut) ++(*corruptedSkippedOut);
                continue;
            }
            if (qint64(seq) <= afterSequence)
                continue;
            CdcRawEvent ev;
            if (!decodeEventJson(payload, ev)) {
                if (corruptedSkippedOut) ++(*corruptedSkippedOut);
                continue;
            }
            ev.cursor.sequence = qint64(seq);
            out.push_back(std::move(ev));
        }
    }
    return out;
}

int CdcWalLog::compactBefore(qint64 minKeepSequence, QString *errorOut) {
    QMutexLocker lock(&mutex_);
    const QVector<int> segs = listSegmentIndicesLocked();
    int removed = 0;
    for (int si = 0; si < int(segs.size()); ++si) {
        const int segIdx = segs.at(si);
        if (segIdx >= currentSegment_)
            continue;
        const QString path = segmentFilePath(segIdx);
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            continue;
        qint64 maxSeq = 0;
        while (!file.atEnd()) {
            const QByteArray header = file.read(20);
            if (int(header.size()) < 20) break;
            const char *h = header.constData();
            if (readU32Le(h) != kWalMagic) break;
            const std::uint64_t seq = readU64Le(h + 4);
            const std::uint32_t len = readU32Le(h + 12);
            if (len > kMaxFrameBytes) break;
            if (!file.seek(file.pos() + qint64(len))) break;
            if (qint64(seq) > maxSeq) maxSeq = qint64(seq);
        }
        file.close();
        if (maxSeq > 0 && maxSeq < minKeepSequence) {
            if (QFile::remove(path))
                ++removed;
            else if (errorOut)
                *errorOut = QStringLiteral("无法删除旧 WAL 段文件。");
        }
    }
    return removed;
}

qint64 CdcWalLog::lastSequence() const {
    QMutexLocker lock(&mutex_);
    return nextSequence_ - 1;
}

} // namespace quesail

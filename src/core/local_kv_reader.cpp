// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/local_kv_reader.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cstring>
#include <functional>
#include <map>

#ifdef QUESAIL_LOCALKV_ZLIB
#include <zlib.h>
#endif

namespace quesail {
namespace {

constexpr quint32 kBoltMagic = 0xED0CDAEDu;
constexpr quint16 kBoltBranchFlag = 0x01u, kBoltLeafFlag = 0x02u, kBoltMetaFlag = 0x04u;
constexpr quint32 kBoltBucketLeafFlag = 0x01u;
constexpr int kBoltHdr = 16, kBoltMetaLen = 64, kBoltElem = 16, kBoltBucketLen = 16;
constexpr int kBoltMaxDepth = 32, kBoltMaxVisited = 100000;
constexpr qint64 kMaxPageBytes = 64LL * 1024 * 1024;

constexpr quint64 kLevelDbMagic = 0xDB4775248B80FB57ULL;
constexpr quint64 kRocksDbMagic = 0x88E241B785F4CFF7ULL;
constexpr int kLdbFooterLen = 48, kRdbFooterLen = 53, kBlockTrailer = 5;
constexpr int kWalBlockLen = 32768, kWalHdrLen = 7;

constexpr quint64 kMaxDecompressedBytes = 64ULL * 1024 * 1024;
constexpr qint64 kMaxBlockBytes = 64LL * 1024 * 1024;
constexpr int kMaxScanLimit = 5000, kMaxMergedKeys = 50000, kMaxPreviewChars = 512;

inline quint16 le16(const uchar *p) { return quint16(p[0]) | (quint16(p[1]) << 8); }
inline quint32 le32(const uchar *p) {
    return quint32(p[0]) | (quint32(p[1]) << 8) | (quint32(p[2]) << 16) | (quint32(p[3]) << 24);
}
inline quint64 le64(const uchar *p) { return quint64(le32(p)) | (quint64(le32(p + 4)) << 32); }

bool le32At(const QByteArray &b, int off, quint32 &out) {
    if (off < 0 || off + 4 > b.size()) return false;
    out = le32(reinterpret_cast<const uchar *>(b.constData()) + off);
    return true;
}

bool le64At(const QByteArray &b, int off, quint64 &out) {
    if (off < 0 || off + 8 > b.size()) return false;
    out = le64(reinterpret_cast<const uchar *>(b.constData()) + off);
    return true;
}

bool readVarint64(const uchar *d, int n, int &pos, quint64 &out) {
    quint64 res = 0;
    for (int shift = 0; shift <= 63 && pos < n; shift += 7) {
        const uchar c = d[pos++];
        if (shift == 63 && c > 1) return false;
        res |= quint64(c & 0x7Fu) << shift;
        if ((c & 0x80u) == 0) { out = res; return true; }
    }
    return false;
}

bool readVarint32(const uchar *d, int n, int &pos, quint32 &out) {
    quint64 v = 0;
    if (!readVarint64(d, n, pos, v) || v > 0xFFFFFFFFULL) return false;
    out = quint32(v);
    return true;
}

bool readLenPrefixed(const uchar *d, int n, int &pos, QByteArray &out) {
    quint32 len = 0;
    if (!readVarint32(d, n, pos, len) || quint64(pos) + quint64(len) > quint64(n)) return false;
    out = QByteArray(reinterpret_cast<const char *>(d) + pos, int(len));
    pos += int(len);
    return true;
}

int cmpUnsigned(const QByteArray &a, const QByteArray &b) {
    const int minLen = std::min(a.size(), b.size());
    if (minLen > 0) {
        const int c = std::memcmp(a.constData(), b.constData(), size_t(minLen));
        if (c != 0) return c;
    }
    return (a.size() < b.size()) ? -1 : (a.size() > b.size() ? 1 : 0);
}

struct UnsignedKeyLess {
    bool operator()(const QByteArray &a, const QByteArray &b) const { return cmpUnsigned(a, b) < 0; }
};

bool hasPrefix(const QByteArray &k, const QByteArray &p) {
    return p.isEmpty() || (k.size() >= p.size() && std::memcmp(k.constData(), p.constData(), size_t(p.size())) == 0);
}

bool isValidUtf8(const QByteArray &bytes) {
    const auto *p = reinterpret_cast<const uchar *>(bytes.constData());
    for (int i = 0, n = bytes.size(); i < n;) {
        const uchar c = p[i];
        if (c < 0x80) { ++i; }
        else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= n || (p[i + 1] & 0xC0) != 0x80 || c < 0xC2) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= n || (p[i + 1] & 0xC0) != 0x80 || (p[i + 2] & 0xC0) != 0x80) return false;
            const quint32 cp = ((c & 0x0Fu) << 12) | ((p[i + 1] & 0x3Fu) << 6) | (p[i + 2] & 0x3Fu);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= n || (p[i + 1] & 0xC0) != 0x80 || (p[i + 2] & 0xC0) != 0x80 || (p[i + 3] & 0xC0) != 0x80)
                return false;
            const quint32 cp = ((c & 0x07u) << 18) | ((p[i + 1] & 0x3Fu) << 12) | ((p[i + 2] & 0x3Fu) << 6) | (p[i + 3] & 0x3Fu);
            if (cp < 0x10000 || cp > 0x10FFFF) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

bool isLikelyBinary(const QByteArray &bytes, bool allowNewlines) {
    if (bytes.isEmpty()) return false;
    const int n = std::min(int(bytes.size()), 4096);
    int ctrl = 0;
    for (int i = 0; i < n; ++i) {
        const uchar c = static_cast<uchar>(bytes.at(i));
        if (c == 0) return true;
        if (c < 0x20 && !(allowNewlines && (c == '\t' || c == '\r' || c == '\n'))) ++ctrl;
    }
    if ((ctrl > 0 && !allowNewlines) || ctrl * 10 > n) return true;
    int trim = n;
    if (n < bytes.size()) {
        for (int b = 0; b < 3 && trim > 0 && (static_cast<uchar>(bytes.at(trim - 1)) & 0xC0) == 0x80; ++b) --trim;
        if (trim > 0 && (static_cast<uchar>(bytes.at(trim - 1)) & 0xC0) == 0xC0) --trim;
    }
    return !isValidUtf8(bytes.left(trim));
}

QString toHexPreview(const QByteArray &bytes, int maxBytes) {
    static const char kHex[] = "0123456789ABCDEF";
    const int n = std::min(int(bytes.size()), maxBytes);
    QString out;
    out.reserve(n * 3 + 4);
    for (int i = 0; i < n; ++i) {
        if (i > 0) out.append(QLatin1Char(' '));
        const uchar b = static_cast<uchar>(bytes.at(i));
        out.append(QLatin1Char(kHex[(b >> 4) & 0x0F]));
        out.append(QLatin1Char(kHex[b & 0x0F]));
    }
    if (bytes.size() > n) out.append(QStringLiteral(" ..."));
    return out;
}

LocalKvEntry buildEntry(const QByteArray &key, const QByteArray &fullVal,
                        int maxValueBytes, bool includeBinPreview, quint64 seq, const QString &source) {
    LocalKvEntry e;
    e.key = key;
    e.sequence = seq;
    e.source = source;
    e.keyIsBinary = isLikelyBinary(key, false);
    e.keyText = e.keyIsBinary ? (QStringLiteral("0x") + toHexPreview(key, 48).remove(QLatin1Char(' ')))
                              : QString::fromUtf8(key);
    const int cap = qMax(0, maxValueBytes);
    e.truncated = fullVal.size() > cap;
    e.value = e.truncated ? fullVal.left(cap) : fullVal;
    e.valueIsBinary = isLikelyBinary(e.value, true);
    if (e.valueIsBinary) {
        e.valuePreview = includeBinPreview ? toHexPreview(e.value, 64)
                                           : QStringLiteral("<binary %1 bytes>").arg(fullVal.size());
    } else {
        const QString text = QString::fromUtf8(e.value);
        e.valuePreview = (text.size() > kMaxPreviewChars) ? (text.left(kMaxPreviewChars) + QStringLiteral(" ...")) : text;
    }
    return e;
}

// ---------- Snappy pure C++ decompressor ----------

bool decompressSnappy(const QByteArray &input, QByteArray &output, QString *errOut) {
    const auto *in = reinterpret_cast<const uchar *>(input.constData());
    const int n = input.size();
    int pos = 0;
    quint32 outLen = 0;
    if (!readVarint32(in, n, pos, outLen)) {
        if (errOut) *errOut = QStringLiteral("Invalid Snappy length varint");
        return false;
    }
    if (quint64(outLen) > kMaxDecompressedBytes) {
        if (errOut) *errOut = QStringLiteral("Snappy block exceeds 64 MiB safety limit");
        return false;
    }
    output.resize(int(outLen));
    auto *out = reinterpret_cast<uchar *>(output.data());
    quint64 outPos = 0;
    while (pos < n) {
        const uchar tag = in[pos++];
        const uchar type = tag & 0x03u;
        if (type == 0) { // Literal
            const quint32 code = (tag >> 2) & 0x3Fu;
            quint64 litLen = quint64(code) + 1;
            if (code >= 60) {
                const int extra = int(code) - 59;
                if (pos + extra > n) { if (errOut) *errOut = QStringLiteral("Truncated Snappy literal length"); return false; }
                quint64 v = 0;
                for (int i = 0; i < extra; ++i) v |= quint64(in[pos++]) << (i * 8);
                litLen = v + 1;
            }
            if (litLen == 0 || quint64(pos) + litLen > quint64(n) || outPos + litLen > quint64(outLen)) {
                if (errOut) *errOut = QStringLiteral("Snappy literal out of bounds");
                return false;
            }
            std::memcpy(out + outPos, in + pos, size_t(litLen));
            pos += int(litLen);
            outPos += litLen;
        } else { // Copy 1/2/4-byte offset
            quint64 copyLen = 0, off = 0;
            if (type == 1) {
                if (pos + 1 > n) return false;
                copyLen = quint64((tag >> 2) & 0x07u) + 4;
                off = (quint64(tag & 0xE0u) << 3) | quint64(in[pos++]);
            } else if (type == 2) {
                if (pos + 2 > n) return false;
                copyLen = quint64((tag >> 2) & 0x3Fu) + 1;
                off = le16(in + pos); pos += 2;
            } else {
                if (pos + 4 > n) return false;
                copyLen = quint64((tag >> 2) & 0x3Fu) + 1;
                off = le32(in + pos); pos += 4;
            }
            if (off == 0 || off > outPos || outPos + copyLen > quint64(outLen)) {
                if (errOut) *errOut = QStringLiteral("Snappy back-reference out of bounds");
                return false;
            }
            for (quint64 k = 0; k < copyLen; ++k, ++outPos) out[outPos] = out[outPos - off];
        }
    }
    if (outPos != quint64(outLen)) {
        if (errOut) *errOut = QStringLiteral("Snappy output size mismatch");
        return false;
    }
    return true;
}

#ifdef QUESAIL_LOCALKV_ZLIB
bool decompressZlib(const QByteArray &input, QByteArray &output, QString *errOut) {
    z_stream zs;
    std::memset(&zs, 0, sizeof(zs));
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    zs.avail_in = uInt(input.size());
    if (inflateInit(&zs) != Z_OK) { if (errOut) *errOut = QStringLiteral("zlib inflateInit failed"); return false; }
    output.clear();
    char buf[16384];
    int rc = Z_OK;
    while (rc == Z_OK) {
        zs.next_out = reinterpret_cast<Bytef *>(buf);
        zs.avail_out = sizeof(buf);
        rc = inflate(&zs, 0);
        const int produced = int(sizeof(buf) - zs.avail_out);
        if (quint64(output.size()) + quint64(produced) > kMaxDecompressedBytes) {
            inflateEnd(&zs);
            if (errOut) *errOut = QStringLiteral("Zlib block exceeds 64 MiB safety limit");
            return false;
        }
        if (produced > 0) output.append(buf, produced);
    }
    inflateEnd(&zs);
    if (rc != Z_STREAM_END) { if (errOut) *errOut = QStringLiteral("zlib inflate error"); return false; }
    return true;
}
#endif

// ---------- BoltDB (bbolt) pure C++ reader ----------

struct BoltMeta {
    bool structural = false, checksumOk = false;
    quint32 pageSize = 0;
    quint64 rootPage = 0, txId = 0;
};

struct BoltBucketRef {
    bool isInline = false;
    quint64 rootPage = 0;
    QByteArray inlinePage;
};

struct BoltLeaf { bool isBucket = false; QByteArray key, value; };
struct BoltBranch { QByteArray key; quint64 pgid = 0; };

quint64 boltMetaSum(const uchar *m) {
    quint64 h = 14695981039346656037ULL;
    for (int i = 0; i < 56; ++i) { h ^= quint64(m[i]); h *= 1099511628211ULL; }
    return h;
}

BoltMeta parseBoltMeta(const QByteArray &buf, quint64 expectedId) {
    BoltMeta meta;
    if (buf.size() < kBoltHdr + kBoltMetaLen) return meta;
    const auto *p = reinterpret_cast<const uchar *>(buf.constData());
    if (le64(p) != expectedId || (le16(p + 8) & kBoltMetaFlag) == 0) return meta;
    const auto *m = p + kBoltHdr;
    const quint32 magic = le32(m), ps = le32(m + 8);
    if (magic != kBoltMagic || ps < 1024 || ps > 65536 || (ps & (ps - 1)) != 0) return meta;
    meta.structural = true;
    meta.pageSize = ps;
    meta.rootPage = le64(m + 16);
    meta.txId = le64(m + 48);
    meta.checksumOk = (boltMetaSum(m) == le64(m + 56));
    return meta;
}

bool selectBoltMeta(QFile &file, BoltMeta &bestOut, QStringList *warnOut, QString *errOut) {
    const qint64 fsz = file.size();
    if (fsz < kBoltHdr + kBoltMetaLen) {
        if (errOut) *errOut = QStringLiteral("BoltDB file is too small or truncated");
        return false;
    }
    QVector<quint32> cands = {4096, 8192, 16384, 32768, 65536, 1024, 2048};
    if (file.seek(0)) {
        const BoltMeta m0 = parseBoltMeta(file.read(kBoltHdr + kBoltMetaLen), 0);
        if (m0.structural) { cands.removeAll(m0.pageSize); cands.prepend(m0.pageSize); }
    }
    bool hasValid = false, hasStruct = false;
    BoltMeta bestValid, bestStruct;
    for (quint32 ps : cands) {
        for (quint64 id = 0; id <= 1; ++id) {
            const qint64 off = qint64(id) * qint64(ps);
            if (off + kBoltHdr + kBoltMetaLen > fsz || !file.seek(off)) continue;
            const BoltMeta m = parseBoltMeta(file.read(kBoltHdr + kBoltMetaLen), id);
            if (!m.structural || m.pageSize != ps) continue;
            if (m.checksumOk && (!hasValid || m.txId > bestValid.txId)) { bestValid = m; hasValid = true; }
            else if (!m.checksumOk && (!hasStruct || m.txId > bestStruct.txId)) { bestStruct = m; hasStruct = true; }
        }
    }
    if (hasValid) { bestOut = bestValid; return true; }
    if (hasStruct) {
        bestOut = bestStruct;
        if (warnOut) warnOut->append(QStringLiteral("BoltDB meta checksum mismatch; using structural fallback"));
        return true;
    }
    if (errOut) *errOut = QStringLiteral("No valid BoltDB meta page found");
    return false;
}

bool readBoltPage(QFile &file, const BoltMeta &meta, quint64 pgid, QByteArray &out) {
    const qint64 fsz = file.size(), ps = qint64(meta.pageSize);
    if (pgid == 0 || ps <= 0 || qint64(pgid) > fsz / ps) return false;
    const qint64 off = qint64(pgid) * ps;
    if (off + kBoltHdr > fsz || !file.seek(off)) return false;
    const QByteArray hdr = file.read(kBoltHdr);
    if (hdr.size() < kBoltHdr) return false;
    const qint64 total = (1LL + qint64(le32(reinterpret_cast<const uchar *>(hdr.constData()) + 12))) * ps;
    if (total <= 0 || total > kMaxPageBytes || off + total > fsz || !file.seek(off)) return false;
    out = file.read(total);
    return out.size() == total;
}

bool readBoltRef(QFile &file, const BoltMeta &meta, const BoltBucketRef &ref,
                 QSet<quint64> &visited, QByteArray &pageOut, QStringList *warnOut = nullptr) {
    if (visited.size() >= kBoltMaxVisited) return false;
    if (ref.isInline) { pageOut = ref.inlinePage; return pageOut.size() >= kBoltHdr; }
    if (visited.contains(ref.rootPage)) {
        if (warnOut) warnOut->append(QStringLiteral("Cycle detected in BoltDB page %1").arg(ref.rootPage));
        return false;
    }
    visited.insert(ref.rootPage);
    return readBoltPage(file, meta, ref.rootPage, pageOut) && pageOut.size() >= kBoltHdr;
}

bool parseBoltLeaves(const QByteArray &page, QVector<BoltLeaf> &out) {
    out.clear();
    const auto *p = reinterpret_cast<const uchar *>(page.constData());
    const quint16 count = le16(p + 10);
    if ((le16(p + 8) & kBoltLeafFlag) == 0 || kBoltHdr + qint64(count) * kBoltElem > page.size()) return false;
    out.reserve(count);
    for (quint16 i = 0; i < count; ++i) {
        const int eo = kBoltHdr + int(i) * kBoltElem;
        const quint32 fl = le32(p + eo), pos = le32(p + eo + 4), ks = le32(p + eo + 8), vs = le32(p + eo + 12);
        const qint64 ksPos = qint64(eo) + qint64(pos), vsPos = ksPos + qint64(ks);
        if (ksPos < 0 || vsPos + qint64(vs) > page.size()) return false;
        out.append({(fl & kBoltBucketLeafFlag) != 0, page.mid(int(ksPos), int(ks)), page.mid(int(vsPos), int(vs))});
    }
    return true;
}

bool parseBoltBranches(const QByteArray &page, QVector<BoltBranch> &out) {
    out.clear();
    const auto *p = reinterpret_cast<const uchar *>(page.constData());
    const quint16 count = le16(p + 10);
    if ((le16(p + 8) & kBoltBranchFlag) == 0 || kBoltHdr + qint64(count) * kBoltElem > page.size()) return false;
    out.reserve(count);
    for (quint16 i = 0; i < count; ++i) {
        const int eo = kBoltHdr + int(i) * kBoltElem;
        const quint32 pos = le32(p + eo), ks = le32(p + eo + 4);
        const qint64 ksPos = qint64(eo) + qint64(pos);
        if (ksPos < 0 || ksPos + qint64(ks) > page.size()) return false;
        out.append({page.mid(int(ksPos), int(ks)), le64(p + eo + 8)});
    }
    return true;
}

bool bucketFromValue(const QByteArray &val, BoltBucketRef &refOut) {
    if (val.size() < kBoltBucketLen) return false;
    quint64 root = 0;
    if (!le64At(val, 0, root)) return false;
    if (root == 0) {
        if (val.size() < kBoltBucketLen + kBoltHdr) return false;
        refOut = {true, 0, val.mid(kBoltBucketLen)};
        return true;
    }
    refOut = {false, root, QByteArray()};
    return true;
}

int branchStartIndex(const QVector<BoltBranch> &branches, const QByteArray &lower) {
    if (lower.isEmpty()) return 0;
    int idx = 0;
    for (int i = 1; i < branches.size(); ++i) {
        if (cmpUnsigned(branches.at(i).key, lower) <= 0) idx = i;
        else break;
    }
    return idx;
}

void collectBoltBuckets(QFile &file, const BoltMeta &meta, const BoltBucketRef &ref,
                        const QString &parentPath, int depth, QSet<quint64> &visited,
                        QVector<LocalKvBucketInfo> &out, QStringList *warnOut) {
    QByteArray page;
    if (depth > kBoltMaxDepth || !readBoltRef(file, meta, ref, visited, page, warnOut)) return;
    const quint16 flags = le16(reinterpret_cast<const uchar *>(page.constData()) + 8);
    if ((flags & kBoltBranchFlag) != 0) {
        QVector<BoltBranch> brs;
        if (!parseBoltBranches(page, brs)) return;
        for (const BoltBranch &br : brs)
            collectBoltBuckets(file, meta, {false, br.pgid, {}}, parentPath, depth + 1, visited, out, warnOut);
        return;
    }
    QVector<BoltLeaf> leaves;
    if ((flags & kBoltLeafFlag) == 0 || !parseBoltLeaves(page, leaves)) return;
    for (const BoltLeaf &lf : leaves) {
        BoltBucketRef sub;
        if (!lf.isBucket || !bucketFromValue(lf.value, sub)) continue;
        LocalKvBucketInfo info;
        info.name = QString::fromUtf8(lf.key);
        info.parentPath = parentPath;
        info.fullPath = parentPath.isEmpty() ? info.name : (parentPath + QLatin1Char('/') + info.name);
        info.rootPage = sub.rootPage;
        info.isInline = sub.isInline;
        if (sub.isInline && sub.inlinePage.size() >= kBoltHdr) {
            info.estimatedKeys = le16(reinterpret_cast<const uchar *>(sub.inlinePage.constData()) + 10);
        } else if (!sub.isInline) {
            QByteArray sp;
            if (readBoltPage(file, meta, sub.rootPage, sp) && sp.size() >= kBoltHdr) {
                const auto *spPtr = reinterpret_cast<const uchar *>(sp.constData());
                if ((le16(spPtr + 8) & kBoltLeafFlag) != 0) info.estimatedKeys = le16(spPtr + 10);
            }
        }
        out.append(info);
        collectBoltBuckets(file, meta, sub, info.fullPath, depth + 1, visited, out, warnOut);
    }
}

bool findBoltSubBucket(QFile &file, const BoltMeta &meta, const BoltBucketRef &ref,
                       const QByteArray &target, int depth, QSet<quint64> &visited, BoltBucketRef &foundOut) {
    QByteArray page;
    if (depth > kBoltMaxDepth || !readBoltRef(file, meta, ref, visited, page)) return false;
    const quint16 flags = le16(reinterpret_cast<const uchar *>(page.constData()) + 8);
    if ((flags & kBoltBranchFlag) != 0) {
        QVector<BoltBranch> brs;
        if (!parseBoltBranches(page, brs) || brs.isEmpty()) return false;
        return findBoltSubBucket(file, meta, {false, brs.at(branchStartIndex(brs, target)).pgid, {}},
                                 target, depth + 1, visited, foundOut);
    }
    QVector<BoltLeaf> leaves;
    if ((flags & kBoltLeafFlag) == 0 || !parseBoltLeaves(page, leaves)) return false;
    for (const BoltLeaf &lf : leaves) {
        const int c = cmpUnsigned(lf.key, target);
        if (c == 0 && lf.isBucket) return bucketFromValue(lf.value, foundOut);
        if (c > 0) break;
    }
    return false;
}

void scanBoltNode(QFile &file, const BoltMeta &meta, const BoltBucketRef &ref,
                  const LocalKvScanOptions &opts, const QByteArray &lower, int maxCollect, int depth,
                  QSet<quint64> &visited, QVector<LocalKvEntry> &out, bool &stop, const QString &source) {
    QByteArray page;
    if (stop || depth > kBoltMaxDepth || !readBoltRef(file, meta, ref, visited, page)) return;
    const quint16 flags = le16(reinterpret_cast<const uchar *>(page.constData()) + 8);
    if ((flags & kBoltBranchFlag) != 0) {
        QVector<BoltBranch> brs;
        if (!parseBoltBranches(page, brs) || brs.isEmpty()) return;
        const int start = branchStartIndex(brs, lower);
        for (int i = start; i < brs.size() && !stop; ++i) {
            if (!opts.prefix.isEmpty() && i > start && !hasPrefix(brs.at(i).key, opts.prefix)
                && cmpUnsigned(brs.at(i).key, opts.prefix) > 0) { stop = true; break; }
            scanBoltNode(file, meta, {false, brs.at(i).pgid, {}}, opts, lower, maxCollect, depth + 1,
                         visited, out, stop, source);
        }
        return;
    }
    QVector<BoltLeaf> leaves;
    if ((flags & kBoltLeafFlag) == 0 || !parseBoltLeaves(page, leaves)) return;
    for (const BoltLeaf &lf : leaves) {
        if (!opts.prefix.isEmpty() && !hasPrefix(lf.key, opts.prefix)) {
            if (cmpUnsigned(lf.key, opts.prefix) > 0) { stop = true; break; }
            continue;
        }
        if ((!opts.startAfterKey.isEmpty() && cmpUnsigned(lf.key, opts.startAfterKey) <= 0) || lf.isBucket)
            continue;
        out.append(buildEntry(lf.key, lf.value, opts.maxValueBytes, opts.includeBinaryPreview, meta.txId, source));
        if (out.size() >= maxCollect) { stop = true; break; }
    }
}

qint64 countBoltKeys(QFile &file, const BoltMeta &meta, const BoltBucketRef &ref,
                     int depth, QSet<quint64> &visited) {
    QByteArray page;
    if (depth > kBoltMaxDepth || visited.size() >= 4096 || !readBoltRef(file, meta, ref, visited, page)) return 0;
    const quint16 flags = le16(reinterpret_cast<const uchar *>(page.constData()) + 8);
    if ((flags & kBoltBranchFlag) != 0) {
        QVector<BoltBranch> brs;
        if (!parseBoltBranches(page, brs)) return 0;
        qint64 total = 0;
        for (const BoltBranch &br : brs) total += countBoltKeys(file, meta, {false, br.pgid, {}}, depth + 1, visited);
        return total;
    }
    QVector<BoltLeaf> leaves;
    if ((flags & kBoltLeafFlag) == 0 || !parseBoltLeaves(page, leaves)) return 0;
    qint64 total = 0;
    for (const BoltLeaf &lf : leaves) {
        if (!lf.isBucket) ++total;
        else { BoltBucketRef sub; if (bucketFromValue(lf.value, sub)) total += countBoltKeys(file, meta, sub, depth + 1, visited); }
    }
    return total;
}

// ---------- LevelDB / RocksDB SSTable & WAL readers ----------

struct BlockHandle { quint64 offset = 0, size = 0; };
bool decodeHandle(const uchar *d, int n, int &pos, BlockHandle &out) {
    return readVarint64(d, n, pos, out.offset) && readVarint64(d, n, pos, out.size);
}

enum class FooterKind { Unknown, LevelDb, RocksDb };
struct SstFooter { FooterKind kind = FooterKind::Unknown; BlockHandle metaH, idxH; };

SstFooter parseSstFooter(QFile &file) {
    SstFooter ft;
    const qint64 fsz = file.size();
    if (fsz < kLdbFooterLen || !file.seek(fsz - 8)) return ft;
    quint64 magic = 0;
    if (!le64At(file.read(8), 0, magic)) return ft;
    auto tryDec = [&](int fLen, int hStart, FooterKind kind) -> bool {
        if (fsz < fLen || !file.seek(fsz - fLen)) return false;
        const QByteArray raw = file.read(fLen);
        if (raw.size() != fLen) return false;
        const auto *p = reinterpret_cast<const uchar *>(raw.constData());
        int pos = hStart;
        BlockHandle mH, iH;
        if (!decodeHandle(p, fLen - 8, pos, mH) || !decodeHandle(p, fLen - 8, pos, iH)) return false;
        const qint64 limit = fsz - fLen;
        if (qint64(iH.offset) > limit || qint64(iH.size) > limit
            || qint64(iH.offset) + qint64(iH.size) + kBlockTrailer > fsz) return false;
        ft = {kind, mH, iH};
        return true;
    };
    if (magic == kLevelDbMagic) { tryDec(kLdbFooterLen, 0, FooterKind::LevelDb); }
    else if (magic == kRocksDbMagic) {
        quint32 ver = 0;
        if (fsz >= kRdbFooterLen && file.seek(fsz - 12) && le32At(file.read(4), 0, ver) && ver >= 1 && ver <= 10)
            if (tryDec(kRdbFooterLen, 1, FooterKind::RocksDb)) return ft;
        tryDec(kLdbFooterLen, 0, FooterKind::RocksDb);
    }
    return ft;
}

QString codecName(uchar t) {
    switch (t) {
    case 0: return QStringLiteral("None"); case 1: return QStringLiteral("Snappy");
    case 2: return QStringLiteral("Zlib"); case 3: return QStringLiteral("BZip2");
    case 4: return QStringLiteral("LZ4"); case 5: return QStringLiteral("LZ4HC");
    case 6: return QStringLiteral("Xpress"); case 7: return QStringLiteral("Zstd");
    default: return QStringLiteral("Unknown(%1)").arg(int(t));
    }
}

bool readSstBlock(QFile &file, const BlockHandle &h, QByteArray &out, QStringList *warnOut) {
    if (qint64(h.size) > kMaxBlockBytes || qint64(h.offset) + qint64(h.size) + kBlockTrailer > file.size()) return false;
    if (!file.seek(qint64(h.offset))) return false;
    const QByteArray raw = file.read(qint64(h.size) + kBlockTrailer);
    if (raw.size() != qint64(h.size) + kBlockTrailer) return false;
    const uchar codec = static_cast<uchar>(raw.at(int(h.size)));
    const QByteArray payload = raw.left(int(h.size));
    if (codec == 0x00) { out = payload; return true; }
    if (codec == 0x01) {
        QString err;
        if (decompressSnappy(payload, out, &err)) return true;
        if (warnOut) warnOut->append(QStringLiteral("Snappy decompression failed: %1").arg(err));
        return false;
    }
#ifdef QUESAIL_LOCALKV_ZLIB
    if (codec == 0x02) {
        QString err;
        if (decompressZlib(payload, out, &err)) return true;
        if (warnOut) warnOut->append(QStringLiteral("Zlib decompression failed: %1").arg(err));
        return false;
    }
#endif
    if (warnOut) warnOut->append(QStringLiteral("Unsupported SST block compression codec: %1").arg(codecName(codec)));
    return false;
}

struct BlockEntry { QByteArray key, value; };

bool parseDataBlock(const QByteArray &block, QVector<BlockEntry> &out) {
    out.clear();
    quint32 restarts = 0;
    if (block.size() < 4 || !le32At(block, block.size() - 4, restarts)) return false;
    const qint64 rBytes = qint64(restarts) * 4 + 4;
    if (rBytes > block.size()) return false;
    const int limit = block.size() - int(rBytes);
    const auto *d = reinterpret_cast<const uchar *>(block.constData());
    int pos = 0;
    QByteArray lastKey;
    while (pos < limit) {
        quint32 sh = 0, ns = 0, vl = 0;
        if (!readVarint32(d, limit, pos, sh) || !readVarint32(d, limit, pos, ns) || !readVarint32(d, limit, pos, vl))
            return false;
        if (int(sh) > lastKey.size() || qint64(pos) + qint64(ns) + qint64(vl) > qint64(limit)) return false;
        QByteArray key = lastKey.left(int(sh));
        key.append(block.constData() + pos, int(ns));
        pos += int(ns);
        QByteArray val(block.constData() + pos, int(vl));
        pos += int(vl);
        lastKey = key;
        out.append({key, val});
    }
    return true;
}

struct CandidateRec {
    QByteArray value;
    quint64 sequence = 0;
    bool isDelete = false, fromWal = false;
    QString source;
};

using MergeMap = std::map<QByteArray, CandidateRec, UnsignedKeyLess>;

void insertCandidate(MergeMap &merged, const QByteArray &key, const CandidateRec &rec,
                     QStringList *warnOut, bool &warnedCap) {
    auto it = merged.find(key);
    if (it != merged.end()) {
        if (rec.sequence > it->second.sequence
            || (rec.sequence == it->second.sequence && rec.fromWal && !it->second.fromWal))
            it->second = rec;
        return;
    }
    if (int(merged.size()) >= kMaxMergedKeys) {
        if (!warnedCap && warnOut) {
            warnOut->append(QStringLiteral("Merged key cap (%1) reached during scan").arg(kMaxMergedKeys));
            warnedCap = true;
        }
        return;
    }
    merged.emplace(key, rec);
}

bool decodeInternalKey(const QByteArray &ik, QByteArray &userKey, quint64 &seq, uchar &vtype) {
    quint64 tag = 0;
    if (ik.size() < 8 || !le64At(ik, ik.size() - 8, tag)) return false;
    userKey = ik.left(ik.size() - 8);
    vtype = uchar(tag & 0xFFu);
    seq = tag >> 8;
    return true;
}

void scanSstFile(const QString &path, const LocalKvScanOptions &opts,
                 MergeMap &merged, QStringList *warnOut, bool &warnedCap) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    const SstFooter ft = parseSstFooter(f);
    if (ft.kind == FooterKind::Unknown) {
        if (warnOut) warnOut->append(QStringLiteral("Invalid SSTable footer: %1").arg(QFileInfo(path).fileName()));
        return;
    }
    QByteArray idxBlock;
    QVector<BlockEntry> idxEntries;
    if (!readSstBlock(f, ft.idxH, idxBlock, warnOut) || !parseDataBlock(idxBlock, idxEntries)) return;
    const QString srcName = QFileInfo(path).fileName();
    const QByteArray lower = (cmpUnsigned(opts.prefix, opts.startAfterKey) >= 0) ? opts.prefix : opts.startAfterKey;
    for (const BlockEntry &ie : idxEntries) {
        QByteArray sepUser; quint64 sepSeq = 0; uchar sepType = 0;
        const QByteArray sep = decodeInternalKey(ie.key, sepUser, sepSeq, sepType) ? sepUser : ie.key;
        if (!lower.isEmpty() && cmpUnsigned(sep, lower) < 0) continue;
        BlockHandle dh; int pos = 0;
        if (!decodeHandle(reinterpret_cast<const uchar *>(ie.value.constData()), ie.value.size(), pos, dh)) continue;
        QByteArray dataBlock; QVector<BlockEntry> kvs;
        if (!readSstBlock(f, dh, dataBlock, warnOut) || !parseDataBlock(dataBlock, kvs)) continue;
        for (const BlockEntry &kv : kvs) {
            QByteArray uk; quint64 seq = 0; uchar vt = 0;
            if (!decodeInternalKey(kv.key, uk, seq, vt)) continue;
            if (!opts.prefix.isEmpty() && !hasPrefix(uk, opts.prefix)) {
                if (cmpUnsigned(uk, opts.prefix) > 0) break;
                continue;
            }
            if (!opts.startAfterKey.isEmpty() && cmpUnsigned(uk, opts.startAfterKey) <= 0) continue;
            if (vt == 0 || vt == 7) insertCandidate(merged, uk, {{}, seq, true, false, srcName}, warnOut, warnedCap);
            else if (vt == 1) insertCandidate(merged, uk, {kv.value, seq, false, false, srcName}, warnOut, warnedCap);
            else if (vt == 2) insertCandidate(merged, uk, {kv.value, seq, false, false, srcName + QStringLiteral(" (merge)")}, warnOut, warnedCap);
        }
        if (!opts.prefix.isEmpty() && !hasPrefix(sep, opts.prefix) && cmpUnsigned(sep, opts.prefix) > 0) break;
    }
}

void readWalRecords(const QString &path, const std::function<void(const QByteArray &)> &onRec) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    QByteArray frag;
    bool inFrag = false;
    for (qint64 off = 0, fsz = f.size(); off < fsz && f.seek(off); off += kWalBlockLen) {
        const QByteArray blk = f.read(kWalBlockLen);
        if (blk.isEmpty()) break;
        const auto *p = reinterpret_cast<const uchar *>(blk.constData());
        int pos = 0;
        while (pos + kWalHdrLen <= blk.size()) {
            const quint16 len = le16(p + pos + 4);
            const uchar type = p[pos + 6];
            pos += kWalHdrLen;
            const int extra = (type >= 5 && type <= 8) ? 4 : 0;
            if ((type == 0 && len == 0) || pos + extra + int(len) > blk.size()) break;
            const char *pay = blk.constData() + pos + extra;
            pos += extra + int(len);
            const uchar base = (type >= 5 && type <= 8) ? uchar(type - 4) : type;
            if (base == 1) { inFrag = false; frag.clear(); onRec(QByteArray(pay, int(len))); }
            else if (base == 2) { inFrag = true; frag = QByteArray(pay, int(len)); }
            else if (base == 3 && inFrag && quint64(frag.size()) + len <= kMaxDecompressedBytes) frag.append(pay, int(len));
            else if (base == 4 && inFrag && quint64(frag.size()) + len <= kMaxDecompressedBytes) {
                frag.append(pay, int(len)); onRec(frag); inFrag = false; frag.clear();
            } else { inFrag = false; frag.clear(); }
        }
    }
}

void scanWalFile(const QString &path, const LocalKvScanOptions &opts, quint32 targetCf,
                 MergeMap &merged, QStringList *warnOut, bool &warnedCap) {
    const QString srcName = QFileInfo(path).fileName();
    readWalRecords(path, [&](const QByteArray &rec) {
        if (rec.size() < 12) return;
        const auto *d = reinterpret_cast<const uchar *>(rec.constData());
        const int sz = rec.size();
        const quint64 baseSeq = le64(d);
        const quint32 count = le32(d + 8);
        int pos = 12;
        for (quint32 i = 0; i < count && pos < sz; ++i) {
            const uchar tag = d[pos++];
            quint32 cfId = 0;
            QByteArray k, v;
            bool del = false, skip = false;
            if (tag == 0 || tag == 7) { if (!readLenPrefixed(d, sz, pos, k)) break; del = true; }
            else if (tag == 1 || tag == 2) { if (!readLenPrefixed(d, sz, pos, k) || !readLenPrefixed(d, sz, pos, v)) break; }
            else if (tag == 3) { if (!readLenPrefixed(d, sz, pos, v)) break; skip = true; }
            else if (tag == 4 || tag == 8) { if (!readVarint32(d, sz, pos, cfId) || !readLenPrefixed(d, sz, pos, k)) break; del = true; }
            else if (tag == 5 || tag == 6) {
                if (!readVarint32(d, sz, pos, cfId) || !readLenPrefixed(d, sz, pos, k) || !readLenPrefixed(d, sz, pos, v)) break;
            } else {
                if (warnOut) warnOut->append(QStringLiteral("Unknown WAL WriteBatch tag %1 in %2").arg(int(tag)).arg(srcName));
                break;
            }
            if (skip || cfId != targetCf) continue;
            if (!opts.prefix.isEmpty() && !hasPrefix(k, opts.prefix)) continue;
            if (!opts.startAfterKey.isEmpty() && cmpUnsigned(k, opts.startAfterKey) <= 0) continue;
            insertCandidate(merged, k, {v, baseSeq + i, del, true, srcName}, warnOut, warnedCap);
        }
    });
}

quint64 fileNumPrefix(const QString &name) {
    int end = 0;
    while (end < name.size() && name.at(end).isDigit()) ++end;
    return end == 0 ? 0 : name.left(end).toULongLong();
}

struct LsmPlan {
    LocalKvFormat format = LocalKvFormat::Unknown;
    QStringList sstFiles, walFiles, warnings;
    QMap<quint32, QString> cfs;
};

LsmPlan resolveLsmDir(const QString &dirPath) {
    LsmPlan plan;
    plan.cfs.insert(0, QStringLiteral("default"));
    QDir dir(dirPath);
    if (!dir.exists()) return plan;

    QMap<quint64, QString> diskSsts, diskWals;
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::Readable, QDir::Name)) {
        const QString lower = fi.fileName().toLower();
        if (lower.endsWith(QStringLiteral(".ldb")) || lower.endsWith(QStringLiteral(".sst"))) {
            diskSsts.insert(fileNumPrefix(fi.fileName()), fi.absoluteFilePath());
            if (plan.format == LocalKvFormat::Unknown) {
                QFile f(fi.absoluteFilePath());
                if (f.open(QIODevice::ReadOnly)) {
                    const FooterKind k = parseSstFooter(f).kind;
                    if (k == FooterKind::RocksDb) plan.format = LocalKvFormat::RocksDb;
                    else if (k == FooterKind::LevelDb) plan.format = LocalKvFormat::LevelDb;
                }
            }
        } else if (lower.endsWith(QStringLiteral(".log"))) {
            diskWals.insert(fileNumPrefix(fi.fileName()), fi.absoluteFilePath());
        }
    }

    QSet<quint64> activeSsts;
    quint64 minLog = 0;
    bool manifestOk = false;
    QFile curFile(dir.filePath(QStringLiteral("CURRENT")));
    if (curFile.open(QIODevice::ReadOnly)) {
        const QString mName = QString::fromUtf8(curFile.read(256)).trimmed();
        const QString mPath = dir.filePath(mName);
        if (mName.startsWith(QStringLiteral("MANIFEST-")) && !mName.contains(QLatin1Char('/'))
            && !mName.contains(QLatin1Char('\\')) && !mName.contains(QStringLiteral(".."))
            && QFileInfo::exists(mPath)) {
            manifestOk = true;
            readWalRecords(mPath, [&](const QByteArray &rec) {
                const auto *d = reinterpret_cast<const uchar *>(rec.constData());
                const int sz = rec.size();
                int pos = 0;
                quint32 curCf = 0;
                while (pos < sz) {
                    quint32 tag = 0, v32 = 0; quint64 v64 = 0, fnum = 0, fsz = 0; QByteArray tmp;
                    if (!readVarint32(d, sz, pos, tag)) break;
                    if (tag == 1) { if (!readLenPrefixed(d, sz, pos, tmp)) break; }
                    else if (tag == 2) { if (!readVarint64(d, sz, pos, v64)) break; minLog = qMax(minLog, v64); }
                    else if (tag == 3 || tag == 4 || tag == 9) { if (!readVarint64(d, sz, pos, v64)) break; }
                    else if (tag == 5) { if (!readVarint32(d, sz, pos, v32) || !readLenPrefixed(d, sz, pos, tmp)) break; }
                    else if (tag == 6) { if (!readVarint32(d, sz, pos, v32) || !readVarint64(d, sz, pos, v64)) break; activeSsts.remove(v64); }
                    else if (tag == 7 || tag == 100) {
                        if (!readVarint32(d, sz, pos, v32) || !readVarint64(d, sz, pos, fnum)
                            || !readVarint64(d, sz, pos, fsz) || !readLenPrefixed(d, sz, pos, tmp)
                            || !readLenPrefixed(d, sz, pos, tmp)) break;
                        activeSsts.insert(fnum);
                    } else if (tag == 101) {
                        if (!readVarint64(d, sz, pos, fnum) || !readVarint64(d, sz, pos, fsz)
                            || !readLenPrefixed(d, sz, pos, tmp) || !readLenPrefixed(d, sz, pos, tmp)) break;
                        activeSsts.insert(fnum);
                    } else if (tag == 200) { if (!readVarint32(d, sz, pos, curCf)) break; }
                    else if (tag == 201) {
                        if (!readLenPrefixed(d, sz, pos, tmp)) break;
                        plan.cfs.insert(curCf, QString::fromUtf8(tmp));
                        if (plan.format == LocalKvFormat::Unknown) plan.format = LocalKvFormat::RocksDb;
                    } else if (tag == 202) { plan.cfs.remove(curCf); }
                    else if (tag == 203) { if (!readVarint32(d, sz, pos, v32)) break; }
                    else { break; }
                }
            });
        }
    }

    if (manifestOk && !activeSsts.isEmpty()) {
        for (auto it = diskSsts.constBegin(); it != diskSsts.constEnd(); ++it)
            if (activeSsts.contains(it.key())) plan.sstFiles.append(it.value());
    }
    if (plan.sstFiles.isEmpty()) {
        for (auto it = diskSsts.constBegin(); it != diskSsts.constEnd(); ++it) plan.sstFiles.append(it.value());
    }
    for (auto it = diskWals.constBegin(); it != diskWals.constEnd(); ++it)
        if (!manifestOk || it.key() >= minLog) plan.walFiles.append(it.value());
    if (plan.format == LocalKvFormat::Unknown && (!plan.sstFiles.isEmpty() || !plan.walFiles.isEmpty())) {
        const bool hasCurrent = QFileInfo::exists(dir.filePath(QStringLiteral("CURRENT")));
        const bool hasIdentity = QFileInfo::exists(dir.filePath(QStringLiteral("IDENTITY")));
        if (hasIdentity) plan.format = LocalKvFormat::RocksDb;
        else if (hasCurrent || (!plan.walFiles.isEmpty() && plan.sstFiles.isEmpty())) plan.format = LocalKvFormat::LevelDb;
    }
    return plan;
}

qint64 dirSizeBytes(const QString &path) {
    qint64 total = 0;
    for (const QFileInfo &fi : QDir(path).entryInfoList(QDir::Files | QDir::Readable)) total += fi.size();
    return total;
}

void finalizePage(LocalKvScanResult &res, int limit) {
    if (res.entries.size() > limit) {
        res.entries.resize(limit);
        res.hasMore = true;
        res.nextCursor = res.entries.last().key;
    }
    res.ok = true;
}

} // namespace

QString localKvFormatName(LocalKvFormat format) {
    switch (format) {
    case LocalKvFormat::BoltDb: return QStringLiteral("BoltDB");
    case LocalKvFormat::LevelDb: return QStringLiteral("LevelDB");
    case LocalKvFormat::RocksDb: return QStringLiteral("RocksDB");
    case LocalKvFormat::Unknown:
    default: return QStringLiteral("Unknown");
    }
}

LocalKvFormat detectLocalKvFormat(const QString &path) {
    const QFileInfo fi(path);
    if (path.isEmpty() || !fi.exists()) return LocalKvFormat::Unknown;
    if (fi.isFile()) {
        QFile f(path);
        BoltMeta m;
        return (f.open(QIODevice::ReadOnly) && selectBoltMeta(f, m, nullptr, nullptr))
                   ? LocalKvFormat::BoltDb : LocalKvFormat::Unknown;
    }
    return fi.isDir() ? resolveLsmDir(path).format : LocalKvFormat::Unknown;
}

LocalKvStoreInfo inspectLocalKvStore(const QString &path) {
    LocalKvStoreInfo info;
    info.path = path;
    const QFileInfo fi(path);
    if (path.isEmpty() || !fi.exists()) { info.error = QStringLiteral("Path does not exist"); return info; }
    if (fi.isFile()) {
        info.sizeBytes = fi.size();
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) { info.error = QStringLiteral("Failed to open file for reading"); return info; }
        BoltMeta m;
        if (!selectBoltMeta(f, m, &info.warnings, &info.error)) return info;
        info.ok = true; info.format = LocalKvFormat::BoltDb;
        info.pageSize = int(m.pageSize); info.txId = m.txId;
        if (m.rootPage != 0) { QSet<quint64> vis; info.estimatedKeyCount = countBoltKeys(f, m, {false, m.rootPage, {}}, 0, vis); }
        return info;
    }
    if (fi.isDir()) {
        const LsmPlan plan = resolveLsmDir(path);
        if (plan.format == LocalKvFormat::Unknown) {
            info.error = QStringLiteral("Directory does not contain a valid LevelDB or RocksDB store");
            return info;
        }
        info.ok = true; info.format = plan.format; info.sizeBytes = dirSizeBytes(path);
        info.tableFileCount = plan.sstFiles.size(); info.walFileCount = plan.walFiles.size();
        info.warnings = plan.warnings;
        return info;
    }
    info.error = QStringLiteral("Unsupported path type");
    return info;
}

QVector<LocalKvBucketInfo> listLocalKvBuckets(const QString &path, QString *errorOut, QStringList *warningsOut) {
    QVector<LocalKvBucketInfo> out;
    const QFileInfo fi(path);
    if (!fi.exists()) { if (errorOut) *errorOut = QStringLiteral("Path does not exist"); return out; }
    if (fi.isFile()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) { if (errorOut) *errorOut = QStringLiteral("Failed to open BoltDB file"); return out; }
        BoltMeta m;
        if (!selectBoltMeta(f, m, warningsOut, errorOut)) return out;
        if (m.rootPage != 0) { QSet<quint64> vis; collectBoltBuckets(f, m, {false, m.rootPage, {}}, {}, 0, vis, out, warningsOut); }
        return out;
    }
    if (fi.isDir()) {
        const LsmPlan plan = resolveLsmDir(path);
        if (plan.format == LocalKvFormat::Unknown) {
            if (errorOut) *errorOut = QStringLiteral("Directory does not contain a valid LevelDB or RocksDB store");
            return out;
        }
        if (warningsOut) *warningsOut = plan.warnings;
        for (auto it = plan.cfs.constBegin(); it != plan.cfs.constEnd(); ++it) {
            LocalKvBucketInfo b; b.name = it.value(); b.fullPath = it.value(); out.append(b);
        }
        return out;
    }
    if (errorOut) *errorOut = QStringLiteral("Unsupported path type");
    return out;
}

LocalKvScanResult scanLocalKvEntries(const QString &path, const LocalKvScanOptions &options) {
    LocalKvScanResult res;
    const int limit = qBound(1, options.limit, kMaxScanLimit);
    LocalKvScanOptions opts = options;
    opts.limit = limit;
    const QFileInfo fi(path);
    if (!fi.exists()) { res.error = QStringLiteral("Path does not exist"); return res; }
    if (fi.isFile()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) { res.error = QStringLiteral("Failed to open BoltDB file"); return res; }
        BoltMeta m;
        if (!selectBoltMeta(f, m, &res.warnings, &res.error)) return res;
        BoltBucketRef target = {false, m.rootPage, {}};
        QString srcLabel = QStringLiteral("root");
        if (!opts.bucketPath.isEmpty()) {
            for (const QString &seg : opts.bucketPath.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
                QSet<quint64> navVis; BoltBucketRef next;
                if (!findBoltSubBucket(f, m, target, seg.toUtf8(), 0, navVis, next)) {
                    res.error = QStringLiteral("Bucket not found: %1").arg(opts.bucketPath);
                    return res;
                }
                target = next;
            }
            srcLabel = opts.bucketPath;
        }
        if (target.rootPage != 0 || target.isInline) {
            const QByteArray lower = (cmpUnsigned(opts.prefix, opts.startAfterKey) >= 0) ? opts.prefix : opts.startAfterKey;
            QSet<quint64> vis; bool stop = false;
            scanBoltNode(f, m, target, opts, lower, limit + 1, 0, vis, res.entries, stop, srcLabel);
        }
        finalizePage(res, limit);
        return res;
    }
    if (fi.isDir()) {
        const LsmPlan plan = resolveLsmDir(path);
        if (plan.format == LocalKvFormat::Unknown) {
            res.error = QStringLiteral("Directory does not contain a valid LevelDB or RocksDB store");
            return res;
        }
        res.warnings = plan.warnings;
        quint32 targetCf = 0;
        if (!opts.bucketPath.isEmpty()) {
            bool found = false;
            for (auto it = plan.cfs.constBegin(); it != plan.cfs.constEnd(); ++it)
                if (it.value() == opts.bucketPath) { targetCf = it.key(); found = true; break; }
            if (!found && opts.bucketPath != QStringLiteral("default")) {
                res.error = QStringLiteral("Column family not found: %1").arg(opts.bucketPath);
                return res;
            }
        }
        MergeMap merged; bool warnedCap = false;
        for (const QString &sst : plan.sstFiles) scanSstFile(sst, opts, merged, &res.warnings, warnedCap);
        for (const QString &wal : plan.walFiles) scanWalFile(wal, opts, targetCf, merged, &res.warnings, warnedCap);
        for (auto it = merged.cbegin(); it != merged.cend(); ++it) {
            if (it->second.isDelete) continue;
            res.entries.append(buildEntry(it->first, it->second.value, opts.maxValueBytes,
                                          opts.includeBinaryPreview, it->second.sequence, it->second.source));
            if (res.entries.size() >= limit + 1) break;
        }
        finalizePage(res, limit);
        return res;
    }
    res.error = QStringLiteral("Unsupported path type");
    return res;
}

} // namespace quesail

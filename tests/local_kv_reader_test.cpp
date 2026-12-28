// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/local_kv_reader.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <QVector>
#include <cstring>

namespace {

int gFailures = 0;

void fail(const char *expr, int line, const QString &detail = {}) {
    QTextStream err(stderr);
    err << "FAIL line " << line << ": " << expr << (detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail)) << "\n";
    ++gFailures;
}

#define CHECK(cond) do { if (!(cond)) fail(#cond, __LINE__); } while (false)
#define CHECK_MSG(cond, msg) do { if (!(cond)) fail(#cond, __LINE__, (msg)); } while (false)

void wr16(QByteArray &b, int o, quint16 v) { b[o] = char(v & 0xFFu); b[o + 1] = char((v >> 8) & 0xFFu); }
void wr32(QByteArray &b, int o, quint32 v) { for (int i = 0; i < 4; ++i) b[o + i] = char((v >> (i * 8)) & 0xFFu); }
void wr64(QByteArray &b, int o, quint64 v) { for (int i = 0; i < 8; ++i) b[o + i] = char((v >> (i * 8)) & 0xFFu); }
void ap16(QByteArray &b, quint16 v) { b.append(char(v & 0xFFu)); b.append(char((v >> 8) & 0xFFu)); }
void ap32(QByteArray &b, quint32 v) { for (int i = 0; i < 4; ++i) b.append(char((v >> (i * 8)) & 0xFFu)); }
void ap64(QByteArray &b, quint64 v) { for (int i = 0; i < 8; ++i) b.append(char((v >> (i * 8)) & 0xFFu)); }
void apVar(QByteArray &b, quint64 v) { while (v >= 0x80u) { b.append(char((v & 0x7Fu) | 0x80u)); v >>= 7; } b.append(char(v)); }
void apStr(QByteArray &b, const QByteArray &s) { apVar(b, quint64(s.size())); b.append(s); }

bool writeBytes(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
}

// ---------- BoltDB fixture ----------

constexpr int kPageSz = 4096;

quint64 boltSum(const uchar *m) {
    quint64 h = 14695981039346656037ULL;
    for (int i = 0; i < 56; ++i) { h ^= quint64(m[i]); h *= 1099511628211ULL; }
    return h;
}

QByteArray boltMetaPage(quint64 id, quint64 root, quint64 hwm, quint64 txId) {
    QByteArray p(kPageSz, '\0');
    wr64(p, 0, id); wr16(p, 8, 0x04);
    wr32(p, 16, 0xED0CDAEDu); wr32(p, 20, 2); wr32(p, 24, quint32(kPageSz));
    wr64(p, 32, root); wr64(p, 56, hwm); wr64(p, 64, txId);
    wr64(p, 72, boltSum(reinterpret_cast<const uchar *>(p.constData()) + 16));
    return p;
}

struct Leaf { quint32 flags = 0; QByteArray k, v; };
struct Branch { QByteArray k; quint64 pgid = 0; };

QByteArray boltLeafPage(quint64 id, const QVector<Leaf> &items, int fixedSz = kPageSz) {
    const int hdrEnd = 16 + items.size() * 16;
    QByteArray pay;
    QVector<int> rels;
    for (int i = 0; i < items.size(); ++i) {
        rels.append(hdrEnd + pay.size() - (16 + i * 16));
        pay.append(items.at(i).k); pay.append(items.at(i).v);
    }
    QByteArray p(fixedSz > 0 ? fixedSz : (hdrEnd + pay.size()), '\0');
    wr64(p, 0, id); wr16(p, 8, 0x02); wr16(p, 10, quint16(items.size()));
    for (int i = 0; i < items.size(); ++i) {
        const int eo = 16 + i * 16;
        wr32(p, eo, items.at(i).flags); wr32(p, eo + 4, quint32(rels.at(i)));
        wr32(p, eo + 8, quint32(items.at(i).k.size())); wr32(p, eo + 12, quint32(items.at(i).v.size()));
    }
    std::memcpy(p.data() + hdrEnd, pay.constData(), size_t(pay.size()));
    return p;
}

QByteArray boltBranchPage(quint64 id, const QVector<Branch> &items) {
    QByteArray p(kPageSz, '\0');
    wr64(p, 0, id); wr16(p, 8, 0x01); wr16(p, 10, quint16(items.size()));
    int cur = 16 + items.size() * 16;
    for (int i = 0; i < items.size(); ++i) {
        const int eo = 16 + i * 16;
        wr32(p, eo, quint32(cur - eo)); wr32(p, eo + 4, quint32(items.at(i).k.size()));
        wr64(p, eo + 8, items.at(i).pgid);
        std::memcpy(p.data() + cur, items.at(i).k.constData(), size_t(items.at(i).k.size()));
        cur += items.at(i).k.size();
    }
    return p;
}

QByteArray bucketVal(quint64 root, quint64 seq = 0, const QByteArray &inlinePg = {}) {
    QByteArray v(16, '\0'); wr64(v, 0, root); wr64(v, 8, seq); v.append(inlinePg); return v;
}

QString makeBoltFixture(const QString &dir) {
    const QString path = QDir(dir).filePath(QStringLiteral("sample.db"));
    QByteArray db;
    db.append(boltMetaPage(0, 2, 7, 3)); // stale meta
    db.append(boltMetaPage(1, 2, 7, 7)); // active meta
    db.append(boltLeafPage(2, {{1u, "meta", bucketVal(6, 1)}, {1u, "users", bucketVal(3, 12)}}));
    db.append(boltBranchPage(3, {{"user:001", 4}, {"user:007", 5}}));
    QVector<Leaf> l1, l2;
    for (int i = 1; i <= 12; ++i) {
        const QByteArray k = QStringLiteral("user:%1").arg(i, 3, 10, QLatin1Char('0')).toUtf8();
        const QByteArray v = (i == 1) ? QByteArray("{\"id\":1,\"name\":\"Alice\"}")
                           : (i == 2) ? QByteArray(300, 'X')
                                      : QStringLiteral("val-%1").arg(i).toUtf8();
        (i <= 6 ? l1 : l2).append({0u, k, v});
    }
    db.append(boltLeafPage(4, l1));
    db.append(boltLeafPage(5, l2));
    const QByteArray inlinePg = boltLeafPage(0, {{0u, "mode", "readonly"}, {0u, "version", "2"}}, 0);
    db.append(boltLeafPage(6, {{1u, "config", bucketVal(0, 2, inlinePg)}}));
    CHECK(writeBytes(path, db));
    return path;
}

// ---------- LevelDB / RocksDB fixtures ----------

QByteArray internalKey(const QByteArray &uk, quint64 seq, uchar t) {
    QByteArray o = uk; ap64(o, (seq << 8) | quint64(t)); return o;
}

struct Kv { QByteArray k; quint64 seq = 0; uchar t = 1; QByteArray v; };

QByteArray buildDataBlock(const QVector<Kv> &kvs) {
    QByteArray blk, last;
    for (const Kv &kv : kvs) {
        const QByteArray ik = internalKey(kv.k, kv.seq, kv.t);
        int sh = 0;
        while (sh < last.size() && sh < ik.size() && last.at(sh) == ik.at(sh)) ++sh;
        const int ns = ik.size() - sh;
        apVar(blk, quint64(sh)); apVar(blk, quint64(ns)); apVar(blk, quint64(kv.v.size()));
        blk.append(ik.constData() + sh, ns); blk.append(kv.v);
        last = ik;
    }
    ap32(blk, 0); ap32(blk, 1);
    return blk;
}

QByteArray buildIndexBlock(const QVector<QPair<QByteArray, QPair<quint64, quint64>>> &ents) {
    QByteArray blk;
    for (const auto &e : ents) {
        QByteArray h; apVar(h, e.second.first); apVar(h, e.second.second);
        apVar(blk, 0); apVar(blk, quint64(e.first.size())); apVar(blk, quint64(h.size()));
        blk.append(e.first); blk.append(h);
    }
    ap32(blk, 0); ap32(blk, 1);
    return blk;
}

QByteArray encodeSnappy(const QByteArray &raw) {
    QByteArray out; apVar(out, quint64(raw.size()));
    const QByteArray pat("hello-snappy-world-");
    const int idx = raw.indexOf(pat);
    if (idx < 0 || raw.indexOf(pat, idx + pat.size()) < 0) {
        for (int p = 0; p < raw.size();) {
            const int c = qMin(59, raw.size() - p);
            out.append(char(((c - 1) << 2) | 0x00)); out.append(raw.constData() + p, c); p += c;
        }
        return out;
    }
    const int litEnd = idx + pat.size();
    for (int p = 0; p < litEnd;) {
        const int c = qMin(59, litEnd - p);
        out.append(char(((c - 1) << 2) | 0x00)); out.append(raw.constData() + p, c); p += c;
    }
    for (int p = litEnd; p < raw.size();) {
        const int rem = raw.size() - p;
        if (rem >= 8 && raw.mid(p, 8) == raw.mid(p - pat.size(), 8)) {
            const quint32 off = quint32(pat.size());
            out.append(char((((8 - 4) & 7u) << 2) | (((off >> 8) & 7u) << 5) | 1u));
            out.append(char(off & 0xFFu)); p += 8;
        } else if (rem >= pat.size() && raw.mid(p, pat.size()) == raw.mid(p - pat.size(), pat.size())) {
            out.append(char((((quint32(pat.size()) - 1) & 0x3Fu) << 2) | 2u));
            ap16(out, quint16(pat.size())); p += pat.size();
        } else {
            const int c = qMin(59, rem);
            out.append(char(((c - 1) << 2) | 0x00)); out.append(raw.constData() + p, c); p += c;
        }
    }
    return out;
}

QByteArray wrapBlock(const QByteArray &raw, bool snappy) {
    QByteArray pay = snappy ? encodeSnappy(raw) : raw;
    pay.append(char(snappy ? 1 : 0)); ap32(pay, 0x12345678u);
    return pay;
}

QByteArray buildSst(const QVector<QPair<QByteArray, bool>> &blocks, const QVector<QByteArray> &seps, bool rdb) {
    QByteArray f;
    QVector<QPair<QByteArray, QPair<quint64, quint64>>> idx;
    for (int i = 0; i < blocks.size(); ++i) {
        const quint64 off = quint64(f.size());
        const QByteArray w = wrapBlock(blocks.at(i).first, blocks.at(i).second);
        f.append(w); idx.append({seps.at(i), {off, quint64(w.size() - 5)}});
    }
    const quint64 idxOff = quint64(f.size());
    const QByteArray iw = wrapBlock(buildIndexBlock(idx), false);
    f.append(iw);
    QByteArray hs; apVar(hs, 0); apVar(hs, 0); apVar(hs, idxOff); apVar(hs, quint64(iw.size() - 5));
    if (rdb) {
        QByteArray ft(53, '\0'); ft[0] = char(1);
        std::memcpy(ft.data() + 1, hs.constData(), size_t(hs.size()));
        wr32(ft, 41, 2); wr64(ft, 45, 0x88E241B785F4CFF7ULL); f.append(ft);
    } else {
        QByteArray ft(48, '\0');
        std::memcpy(ft.data(), hs.constData(), size_t(hs.size()));
        wr64(ft, 40, 0xDB4775248B80FB57ULL); f.append(ft);
    }
    return f;
}

QByteArray walRec(const QByteArray &pay) {
    QByteArray r; ap32(r, 0xAABBCCDDu); ap16(r, quint16(pay.size())); r.append(char(1)); r.append(pay); return r;
}

bool hasKv(const QVector<quesail::LocalKvEntry> &ents, const QByteArray &k, QByteArray *vOut = nullptr) {
    for (const auto &e : ents) if (e.key == k) { if (vOut) *vOut = e.value; return true; }
    return false;
}

void testBoltDb(const QString &tmp) {
    const QString db = makeBoltFixture(tmp);
    CHECK(quesail::detectLocalKvFormat(db) == quesail::LocalKvFormat::BoltDb);
    const auto info = quesail::inspectLocalKvStore(db);
    CHECK_MSG(info.ok, info.error);
    CHECK(info.format == quesail::LocalKvFormat::BoltDb && info.pageSize == kPageSz && info.txId == 7 && info.estimatedKeyCount == 14);

    QString bErr;
    const auto buckets = quesail::listLocalKvBuckets(db, &bErr);
    CHECK_MSG(bErr.isEmpty(), bErr);
    bool users = false, meta = false, inlineCfg = false;
    for (const auto &b : buckets) {
        if (b.fullPath == QStringLiteral("users") && !b.isInline) users = true;
        if (b.fullPath == QStringLiteral("meta") && !b.isInline) meta = true;
        if (b.fullPath == QStringLiteral("meta/config") && b.isInline) inlineCfg = true;
    }
    CHECK(users && meta && inlineCfg);

    quesail::LocalKvScanOptions cfg; cfg.bucketPath = QStringLiteral("meta/config");
    const auto cfgRes = quesail::scanLocalKvEntries(db, cfg);
    QByteArray v;
    CHECK_MSG(cfgRes.ok && cfgRes.entries.size() == 2, cfgRes.error);
    CHECK(hasKv(cfgRes.entries, "mode", &v) && v == "readonly");
    CHECK(hasKv(cfgRes.entries, "version", &v) && v == "2");

    quesail::LocalKvScanOptions p1; p1.bucketPath = QStringLiteral("users"); p1.limit = 5;
    const auto r1 = quesail::scanLocalKvEntries(db, p1);
    CHECK_MSG(r1.ok && r1.entries.size() == 5 && r1.hasMore && r1.nextCursor == "user:005", r1.error);
    p1.startAfterKey = r1.nextCursor;
    const auto r2 = quesail::scanLocalKvEntries(db, p1);
    CHECK_MSG(r2.ok && r2.entries.size() == 5 && r2.hasMore && r2.entries.first().key == "user:006", r2.error);

    quesail::LocalKvScanOptions pref; pref.bucketPath = QStringLiteral("users"); pref.prefix = "user:01";
    const auto prefRes = quesail::scanLocalKvEntries(db, pref);
    CHECK_MSG(prefRes.ok && prefRes.entries.size() == 3, prefRes.error);

    quesail::LocalKvScanOptions trunc; trunc.bucketPath = QStringLiteral("users"); trunc.prefix = "user:002"; trunc.maxValueBytes = 16;
    const auto tRes = quesail::scanLocalKvEntries(db, trunc);
    CHECK_MSG(tRes.ok && tRes.entries.size() == 1 && tRes.entries.first().truncated && tRes.entries.first().value.size() == 16, tRes.error);
}

void testLevelDb(const QString &tmp) {
    const QString dir = QDir(tmp).filePath(QStringLiteral("leveldb"));
    QDir().mkpath(dir); QDir d(dir);
    const QByteArray pat("hello-snappy-world-");
    const QByteArray expected = pat + pat + pat;

    const QByteArray b1 = buildDataBlock({{"a", 1, 1, "alpha"}, {"b", 2, 1, "beta"}});
    const QByteArray b2 = buildDataBlock({{"comp:1", 4, 1, expected}, {"comp:2", 5, 1, expected + "-two"}, {"deleted", 3, 1, "should-hide"}});
    CHECK(writeBytes(d.filePath(QStringLiteral("000002.ldb")),
                     buildSst({{b1, false}, {b2, true}}, {internalKey("b", 2, 1), internalKey("deleted", 3, 1)}, false)));

    const QByteArray b3 = buildDataBlock({{"deleted", 10, 0, {}}});
    CHECK(writeBytes(d.filePath(QStringLiteral("000003.ldb")), buildSst({{b3, false}}, {internalKey("deleted", 10, 0)}, false)));

    QByteArray edit;
    apVar(edit, 7); apVar(edit, 0); apVar(edit, 2); apVar(edit, 100);
    apStr(edit, internalKey("a", 1, 1)); apStr(edit, internalKey("deleted", 3, 1));
    apVar(edit, 7); apVar(edit, 0); apVar(edit, 3); apVar(edit, 100);
    apStr(edit, internalKey("deleted", 10, 0)); apStr(edit, internalKey("deleted", 10, 0));
    CHECK(writeBytes(d.filePath(QStringLiteral("MANIFEST-000001")), walRec(edit)));
    CHECK(writeBytes(d.filePath(QStringLiteral("CURRENT")), "MANIFEST-000001\n"));

    QByteArray wb; ap64(wb, 20); ap32(wb, 3);
    wb.append(char(1)); apStr(wb, "a"); apStr(wb, "alpha-updated");
    wb.append(char(0)); apStr(wb, "b");
    wb.append(char(1)); apStr(wb, "wal:1"); apStr(wb, "from-wal");
    CHECK(writeBytes(d.filePath(QStringLiteral("000004.log")), walRec(wb)));

    CHECK(quesail::detectLocalKvFormat(dir) == quesail::LocalKvFormat::LevelDb);
    const auto info = quesail::inspectLocalKvStore(dir);
    CHECK_MSG(info.ok && info.format == quesail::LocalKvFormat::LevelDb && info.tableFileCount == 2 && info.walFileCount == 1, info.error);
    const auto buckets = quesail::listLocalKvBuckets(dir);
    CHECK(buckets.size() == 1 && buckets.first().name == QStringLiteral("default"));

    const auto res = quesail::scanLocalKvEntries(dir, {});
    QByteArray v;
    CHECK_MSG(res.ok, res.error);
    CHECK(hasKv(res.entries, "a", &v) && v == "alpha-updated");
    CHECK(!hasKv(res.entries, "b") && !hasKv(res.entries, "deleted"));
    CHECK(hasKv(res.entries, "wal:1", &v) && v == "from-wal");
    CHECK(hasKv(res.entries, "comp:1", &v) && v == expected);
    CHECK(hasKv(res.entries, "comp:2", &v) && v == (expected + "-two"));

    quesail::LocalKvScanOptions pref; pref.prefix = "comp:";
    const auto prefRes = quesail::scanLocalKvEntries(dir, pref);
    CHECK_MSG(prefRes.ok && prefRes.entries.size() == 2, prefRes.error);
}

void testRocksDb(const QString &tmp) {
    const QString dir = QDir(tmp).filePath(QStringLiteral("rocksdb"));
    QDir().mkpath(dir);
    const QByteArray b = buildDataBlock({{"rock:1", 1, 1, "{\"engine\":\"rocksdb\"}"}, {"rock:2", 2, 1, "val2"}});
    CHECK(writeBytes(QDir(dir).filePath(QStringLiteral("000001.sst")), buildSst({{b, false}}, {internalKey("rock:2", 2, 1)}, true)));
    CHECK(quesail::detectLocalKvFormat(dir) == quesail::LocalKvFormat::RocksDb);
    const auto info = quesail::inspectLocalKvStore(dir);
    CHECK_MSG(info.ok && info.format == quesail::LocalKvFormat::RocksDb && info.tableFileCount == 1, info.error);
    const auto res = quesail::scanLocalKvEntries(dir, {});
    QByteArray v;
    CHECK_MSG(res.ok, res.error);
    CHECK(hasKv(res.entries, "rock:1", &v) && v == "{\"engine\":\"rocksdb\"}");
    CHECK(hasKv(res.entries, "rock:2", &v) && v == "val2");
}

void testCorruptAndEdgeCases(const QString &tmp) {
    QDir d(tmp);
    const QString emptyF = d.filePath(QStringLiteral("empty.db"));
    CHECK(writeBytes(emptyF, {}));
    CHECK(quesail::detectLocalKvFormat(emptyF) == quesail::LocalKvFormat::Unknown);
    CHECK(!quesail::inspectLocalKvStore(emptyF).ok && !quesail::inspectLocalKvStore(emptyF).error.isEmpty());

    const QString badF = d.filePath(QStringLiteral("garbage.db"));
    CHECK(writeBytes(badF, QByteArray(8192, '\x5A')));
    CHECK(quesail::detectLocalKvFormat(badF) == quesail::LocalKvFormat::Unknown);
    CHECK(!quesail::scanLocalKvEntries(badF, {}).ok && !quesail::scanLocalKvEntries(badF, {}).error.isEmpty());

    const QString truncF = d.filePath(QStringLiteral("trunc.db"));
    CHECK(writeBytes(truncF, QByteArray(40, '\x01')));
    CHECK(!quesail::inspectLocalKvStore(truncF).ok && !quesail::inspectLocalKvStore(truncF).error.isEmpty());

    const QString emptyD = d.filePath(QStringLiteral("empty_dir"));
    QDir().mkpath(emptyD);
    CHECK(quesail::detectLocalKvFormat(emptyD) == quesail::LocalKvFormat::Unknown);
    CHECK(!quesail::inspectLocalKvStore(emptyD).ok && !quesail::inspectLocalKvStore(emptyD).error.isEmpty());

    const QString badLsm = d.filePath(QStringLiteral("bad_lsm"));
    QDir().mkpath(badLsm);
    CHECK(writeBytes(QDir(badLsm).filePath(QStringLiteral("000001.ldb")), QByteArray(64, '\xFF')));
    CHECK(!quesail::inspectLocalKvStore(badLsm).ok && !quesail::inspectLocalKvStore(badLsm).error.isEmpty());
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    if (!tmp.isValid()) return 1;
    testBoltDb(tmp.path());
    testLevelDb(tmp.path());
    testRocksDb(tmp.path());
    testCorruptAndEdgeCases(tmp.path());
    if (gFailures > 0) { QTextStream(stderr) << gFailures << " test assertion(s) failed.\n"; return 1; }
    QTextStream(stdout) << "local_kv_reader_test passed.\n";
    return 0;
}

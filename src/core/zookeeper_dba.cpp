// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/zookeeper_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/zookeeper_commands.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxSnapshotNodesHard = 2000;
constexpr int kMaxSnapshotDepthHard = 16;
constexpr int kMaxPreviewBytes = 120;

bool containsControlChars(const QString &text, bool allowWhitespace = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0) return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowWhitespace && (ch == '\n' || ch == '\r' || ch == '\t')) continue;
            return true;
        }
    }
    return false;
}

bool isValidUtf8Text(const QByteArray &bytes, QString *textOut = nullptr) {
    if (bytes.isEmpty()) {
        if (textOut) *textOut = QString{};
        return true;
    }
    for (int i = 0; i < int(bytes.size()); ++i) {
        const unsigned char b = static_cast<unsigned char>(bytes.at(i));
        if (b == 0 || (b < 0x20 && b != '\n' && b != '\r' && b != '\t') || b == 0x7f)
            return false;
    }
    const QString decoded = QString::fromUtf8(bytes);
    if (decoded.toUtf8() != bytes) return false;
    if (textOut) *textOut = decoded;
    return true;
}

QString formatSessionHex(qint64 owner) {
    return owner == 0 ? QString{} : QStringLiteral("0x%1").arg(static_cast<qulonglong>(owner), 0, 16);
}

QString previewDataText(const QByteArray &data, bool isNullData) {
    if (isNullData) return QStringLiteral("<null>");
    if (data.isEmpty()) return QStringLiteral("<empty>");
    const QByteArray slice = data.size() > kMaxPreviewBytes ? data.left(kMaxPreviewBytes) : data;
    QString text;
    if (isValidUtf8Text(slice, &text)) {
        text.replace(QLatin1Char('\n'), QLatin1Char(' '));
        text.replace(QLatin1Char('\r'), QLatin1Char(' '));
        if (int(data.size()) > kMaxPreviewBytes)
            text.append(QStringLiteral(" (%1 B)").arg(int(data.size())));
        return text;
    }
    return QStringLiteral("<binary %1 B>").arg(int(data.size()));
}

QString parentPathOf(const QString &path) {
    const QString norm = normalizeZkPath(path);
    if (norm == QLatin1String("/")) return QStringLiteral("/");
    const int idx = norm.lastIndexOf(QLatin1Char('/'));
    return (idx <= 0) ? QStringLiteral("/") : norm.left(idx);
}

QString leafNameOf(const QString &path) {
    const QString norm = normalizeZkPath(path);
    if (norm == QLatin1String("/")) return QStringLiteral("/");
    const int idx = norm.lastIndexOf(QLatin1Char('/'));
    return (idx < 0) ? norm : norm.mid(idx + 1);
}

QString canonicalAclKey(const QVector<ZkAclEntry> &acl) {
    QStringList parts;
    parts.reserve(int(acl.size()));
    for (int i = 0; i < int(acl.size()); ++i) {
        const auto &e = acl.at(i);
        parts.append(QStringLiteral("%1:%2:%3").arg(e.scheme, e.id, formatZkAclPermString(e.perms)));
    }
    parts.sort();
    return parts.join(QLatin1Char(','));
}

QString formatHostPort(const QString &host, int port) {
    QString h = host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : host.trimmed();
    if (!validateZkHost(h))
        throw std::runtime_error(trText(QStringLiteral("ZooKeeper 主机名包含非法字符")).toStdString());
    const int p = (port >= 1 && port <= 65535) ? port : 2181;
    if (h.contains(QLatin1Char(':')) && !h.startsWith(QLatin1Char('[')))
        h = QLatin1Char('[') + h + QLatin1Char(']');
    return QStringLiteral("%1:%2").arg(h).arg(p);
}

QString formatBytesHuman(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

QJsonObject aclEntryToJson(const ZkAclEntry &entry) {
    QJsonObject obj;
    obj.insert(QStringLiteral("scheme"), entry.scheme);
    obj.insert(QStringLiteral("id"), entry.id);
    obj.insert(QStringLiteral("perms"), entry.perms);
    obj.insert(QStringLiteral("perms_str"), formatZkAclPermString(entry.perms));
    return obj;
}

ZkAclEntry aclEntryFromJson(const QJsonObject &obj) {
    ZkAclEntry e;
    e.scheme = obj.value(QStringLiteral("scheme")).toString().trimmed();
    e.id = obj.value(QStringLiteral("id")).toString();
    if (obj.contains(QStringLiteral("perms"))) {
        const QJsonValue pv = obj.value(QStringLiteral("perms"));
        e.perms = pv.isString() ? parseZkAclPermString(pv.toString()) : int(quesail::jsonInteger(pv, 0));
    } else if (obj.contains(QStringLiteral("permissions"))) {
        e.perms = int(quesail::jsonInteger(obj.value(QStringLiteral("permissions")), 0));
    } else if (obj.contains(QStringLiteral("perms_str"))) {
        e.perms = parseZkAclPermString(obj.value(QStringLiteral("perms_str")).toString());
    }
    return e;
}

qint64 jsonLongField(const QJsonObject &obj, const QString &key) {
    const QJsonValue v = obj.value(key);
    return v.isString() ? v.toString().trimmed().toLongLong() : quesail::jsonInteger(v, 0);
}

QString roleDisplayText(const QString &state) {
    const QString lower = state.trimmed().toLower();
    if (lower == QLatin1String("leader")) return QStringLiteral("Leader");
    if (lower == QLatin1String("follower")) return QStringLiteral("Follower");
    if (lower == QLatin1String("observer")) return QStringLiteral("Observer");
    if (lower == QLatin1String("standalone")) return QStringLiteral("Standalone");
    return lower.isEmpty() ? trText(QStringLiteral("未知")) : state.trimmed();
}

qint64 metricInt64(const QMap<QString, QString> &map, const QString &key, qint64 fallback = 0) {
    const auto it = map.constFind(key);
    if (it == map.constEnd()) return fallback;
    bool ok = false;
    const qint64 val = it.value().trimmed().toLongLong(&ok);
    return ok ? val : fallback;
}

double metricDouble(const QMap<QString, QString> &map, const QString &key, double fallback = 0.0) {
    const auto it = map.constFind(key);
    if (it == map.constEnd()) return fallback;
    bool ok = false;
    const double val = it.value().trimmed().toDouble(&ok);
    return (ok && std::isfinite(val)) ? val : fallback;
}

void addAlert(ZkClusterHealthReport &report, ZkHealthSeverity sev,
              const QString &code, const QString &msg) {
    if (static_cast<int>(sev) > static_cast<int>(report.overallSeverity))
        report.overallSeverity = sev;
    report.alerts.append(ZkHealthAlert{sev, code, msg});
}

QByteArray variantToBytes(const QVariant &v, bool *isNullOut) {
    if (v.isNull()) {
        if (isNullOut) *isNullOut = true;
        return {};
    }
    if (isNullOut) *isNullOut = false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    if (v.typeId() == QMetaType::QByteArray) return v.toByteArray();
#else
    if (v.userType() == QMetaType::QByteArray) return v.toByteArray();
#endif
    return v.toString().toUtf8();
}

QString sanitizeDigestEntryForCli(const ZkAclEntry &entry) {
    if (entry.scheme == QLatin1String("digest"))
        return QStringLiteral("digest:$ZK_DIGEST_CRED");
    return QStringLiteral("%1:%2").arg(entry.scheme, entry.id);
}

QStringList splitNonEmptyLines(const QString &text) {
    return text.split(QRegularExpression(QStringLiteral("\\r?\\n")), Qt::SkipEmptyParts);
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Path & Shell Validation Helpers
// ---------------------------------------------------------------------------

QString normalizeZkPath(const QString &path) {
    QString p = path.trimmed();
    if (p.isEmpty()) return QStringLiteral("/");
    if (!p.startsWith(QLatin1Char('/'))) p.prepend(QLatin1Char('/'));
    while (p.size() > 1 && p.endsWith(QLatin1Char('/'))) p.chop(1);
    return p;
}

QString joinZkPath(const QString &parent, const QString &child) {
    const QString base = normalizeZkPath(parent);
    QString leaf = child.trimmed();
    while (leaf.startsWith(QLatin1Char('/'))) leaf.remove(0, 1);
    while (leaf.endsWith(QLatin1Char('/'))) leaf.chop(1);
    if (leaf.isEmpty()) return base;
    return (base == QLatin1String("/")) ? (QLatin1Char('/') + leaf) : (base + QLatin1Char('/') + leaf);
}

bool validateZkHost(const QString &host) {
    const QString h = host.trimmed();
    if (h.isEmpty() || h.size() > 253 || containsControlChars(h, false)) return false;
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9._:\\[\\]-]+$"));
    return re.match(h).hasMatch();
}

QString zkShellQuoteArg(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

// ---------------------------------------------------------------------------
// 2. ZNode ACL, Subtree JSON Snapshot & Path Diff
// ---------------------------------------------------------------------------

QString exportZkSubtreeJson(const ZkSubtreeSnapshot &snapshot, bool pretty) {
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("quesail-zk-snapshot"));
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("rootPath"), normalizeZkPath(snapshot.rootPath));
    root.insert(QStringLiteral("exportedAt"),
                snapshot.exportedAt.trimmed().isEmpty()
                    ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                    : snapshot.exportedAt.trimmed());

    QVector<ZkNodeSnapshot> sorted = snapshot.nodes;
    std::sort(sorted.begin(), sorted.end(), [](const ZkNodeSnapshot &a, const ZkNodeSnapshot &b) {
        return normalizeZkPath(a.path) < normalizeZkPath(b.path);
    });

    QJsonArray nodesArr;
    for (int i = 0; i < int(sorted.size()); ++i) {
        const auto &n = sorted.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("path"), normalizeZkPath(n.path));
        if (n.isNullData) {
            obj.insert(QStringLiteral("data"), QJsonValue::Null);
            obj.insert(QStringLiteral("null_data"), true);
        } else {
            QString text;
            if (isValidUtf8Text(n.data, &text))
                obj.insert(QStringLiteral("data"), text);
            else
                obj.insert(QStringLiteral("data_b64"), QString::fromLatin1(n.data.toBase64()));
        }
        obj.insert(QStringLiteral("ephemeralOwner"), QString::number(n.ephemeralOwner));
        obj.insert(QStringLiteral("version"), n.version);
        obj.insert(QStringLiteral("aversion"), n.aversion);
        obj.insert(QStringLiteral("cversion"), n.cversion);
        obj.insert(QStringLiteral("czxid"), QString::number(n.czxid));
        obj.insert(QStringLiteral("mzxid"), QString::number(n.mzxid));
        obj.insert(QStringLiteral("dataLength"), n.isNullData ? 0 : int(n.data.size()));
        obj.insert(QStringLiteral("numChildren"), n.numChildren);
        QJsonArray aclArr;
        for (int a = 0; a < int(n.acl.size()); ++a)
            aclArr.append(aclEntryToJson(n.acl.at(a)));
        obj.insert(QStringLiteral("acl"), aclArr);
        nodesArr.append(obj);
    }
    root.insert(QStringLiteral("nodes"), nodesArr);
    return QString::fromUtf8(
        QJsonDocument(root).toJson(pretty ? QJsonDocument::Indented : QJsonDocument::Compact));
}

ZkSubtreeSnapshot parseZkSubtreeJson(const QString &jsonText, QString *errorOut) {
    ZkSubtreeSnapshot snap;
    const QString trimmed = jsonText.trimmed();
    if (trimmed.isEmpty()) {
        if (errorOut) *errorOut = trText(QStringLiteral("快照 JSON 内容为空"));
        return snap;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = trText(QStringLiteral("快照 JSON 解析失败：%1")).arg(err.errorString());
        return snap;
    }
    const QJsonObject root = doc.object();
    snap.rootPath = normalizeZkPath(root.value(QStringLiteral("rootPath")).toString(QStringLiteral("/")));
    snap.exportedAt = root.value(QStringLiteral("exportedAt")).toString();
    const QJsonValue nodesVal = root.value(QStringLiteral("nodes"));
    if (!nodesVal.isArray()) {
        if (errorOut) *errorOut = trText(QStringLiteral("快照 JSON 缺少 nodes 数组"));
        return snap;
    }
    const QJsonArray arr = nodesVal.toArray();
    const int count = std::min(int(arr.size()), kMaxSnapshotNodesHard);
    snap.nodes.reserve(count);
    for (int i = 0; i < count; ++i) {
        if (!arr.at(i).isObject()) continue;
        const QJsonObject obj = arr.at(i).toObject();
        ZkNodeSnapshot node;
        node.path = normalizeZkPath(obj.value(QStringLiteral("path")).toString());
        if (!validZooKeeperPath(node.path)) {
            if (errorOut) *errorOut = trText(QStringLiteral("快照中包含无效的节点路径：%1")).arg(node.path);
            return ZkSubtreeSnapshot{};
        }
        const bool explicitNull = obj.value(QStringLiteral("null_data")).toBool(false);
        if (explicitNull || (obj.contains(QStringLiteral("data")) && obj.value(QStringLiteral("data")).isNull())) {
            node.isNullData = true;
        } else if (obj.contains(QStringLiteral("data_b64"))) {
            const auto decoded = QByteArray::fromBase64Encoding(
                obj.value(QStringLiteral("data_b64")).toString().toLatin1(),
                QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded) {
                if (errorOut) *errorOut = trText(QStringLiteral("节点 %1 的 Base64 数据无效")).arg(node.path);
                return ZkSubtreeSnapshot{};
            }
            node.data = decoded.decoded;
        } else if (obj.contains(QStringLiteral("data"))) {
            node.data = obj.value(QStringLiteral("data")).toString().toUtf8();
        }
        node.ephemeralOwner = jsonLongField(obj, QStringLiteral("ephemeralOwner"));
        node.version = int(quesail::jsonInteger(obj.value(QStringLiteral("version")), 0));
        node.aversion = int(quesail::jsonInteger(obj.value(QStringLiteral("aversion")), 0));
        node.cversion = int(quesail::jsonInteger(obj.value(QStringLiteral("cversion")), 0));
        node.czxid = jsonLongField(obj, QStringLiteral("czxid"));
        node.mzxid = jsonLongField(obj, QStringLiteral("mzxid"));
        node.dataLength = int(quesail::jsonInteger(
            obj.value(QStringLiteral("dataLength")), node.isNullData ? 0 : int(node.data.size())));
        node.numChildren = int(quesail::jsonInteger(obj.value(QStringLiteral("numChildren")), 0));
        const QJsonArray aclArr = obj.value(QStringLiteral("acl")).toArray();
        for (int a = 0; a < int(aclArr.size()) && a < 64; ++a) {
            if (aclArr.at(a).isObject())
                node.acl.append(aclEntryFromJson(aclArr.at(a).toObject()));
        }
        snap.nodes.append(node);
    }
    return snap;
}

ZkSubtreeDiffResult diffZkSubtrees(const ZkSubtreeSnapshot &left,
                                   const ZkSubtreeSnapshot &right) {
    ZkSubtreeDiffResult diff;
    diff.leftRoot = normalizeZkPath(left.rootPath);
    diff.rightRoot = normalizeZkPath(right.rootPath);

    QMap<QString, ZkNodeSnapshot> leftMap, rightMap;
    QSet<QString> allPathsSet;
    for (int i = 0; i < int(left.nodes.size()); ++i) {
        const QString p = normalizeZkPath(left.nodes.at(i).path);
        leftMap.insert(p, left.nodes.at(i));
        allPathsSet.insert(p);
    }
    for (int i = 0; i < int(right.nodes.size()); ++i) {
        const QString p = normalizeZkPath(right.nodes.at(i).path);
        rightMap.insert(p, right.nodes.at(i));
        allPathsSet.insert(p);
    }
    QStringList allPaths;
    allPaths.reserve(int(allPathsSet.size()));
    for (auto it = allPathsSet.constBegin(); it != allPathsSet.constEnd(); ++it)
        allPaths.append(*it);
    allPaths.sort();

    for (int i = 0; i < int(allPaths.size()); ++i) {
        const QString &p = allPaths.at(i);
        const bool inLeft = leftMap.contains(p);
        const bool inRight = rightMap.contains(p);
        if (!inLeft && inRight) {
            const auto &r = rightMap.value(p);
            diff.entries.append(ZkDiffEntry{
                ZkDiffKind::Added, p, {}, r.data, false, r.isNullData, {}, r.acl,
                trText(QStringLiteral("新增节点（%1）")).arg(previewDataText(r.data, r.isNullData))
            });
            ++diff.addedCount;
        } else if (inLeft && !inRight) {
            const auto &l = leftMap.value(p);
            diff.entries.append(ZkDiffEntry{
                ZkDiffKind::Removed, p, l.data, {}, l.isNullData, false, l.acl, {},
                trText(QStringLiteral("删除节点（%1）")).arg(previewDataText(l.data, l.isNullData))
            });
            ++diff.removedCount;
        } else {
            const auto &l = leftMap.value(p);
            const auto &r = rightMap.value(p);
            const bool dataChanged = (l.isNullData != r.isNullData) || (!l.isNullData && l.data != r.data);
            const bool aclChanged = canonicalAclKey(l.acl) != canonicalAclKey(r.acl);
            if (!dataChanged && !aclChanged) continue;
            ZkDiffKind kind = ZkDiffKind::ModifiedBoth;
            QString summary = trText(QStringLiteral("数据与 ACL 均已变更"));
            if (dataChanged && !aclChanged) {
                kind = ZkDiffKind::ModifiedData;
                summary = trText(QStringLiteral("数据变更：%1 → %2"))
                              .arg(previewDataText(l.data, l.isNullData), previewDataText(r.data, r.isNullData));
            } else if (!dataChanged && aclChanged) {
                kind = ZkDiffKind::ModifiedAcl;
                summary = trText(QStringLiteral("ACL 变更：%1 项 → %2 项"))
                              .arg(int(l.acl.size())).arg(int(r.acl.size()));
            }
            diff.entries.append(ZkDiffEntry{kind, p, l.data, r.data, l.isNullData, r.isNullData, l.acl, r.acl, summary});
            ++diff.modifiedCount;
        }
    }
    return diff;
}

// ---------------------------------------------------------------------------
// 3. Ephemeral Node & Distributed Lock Inspector
// ---------------------------------------------------------------------------

bool extractZkSequenceSuffix(const QString &nodeName, QString *prefixOut, qint64 *seqOut) {
    static const QRegularExpression seqRe(QStringLiteral("^(.*)-(\\d{10})$"));
    const QRegularExpressionMatch match = seqRe.match(nodeName);
    if (!match.hasMatch()) return false;
    bool ok = false;
    const qint64 seq = match.captured(2).toLongLong(&ok);
    if (!ok) return false;
    QString prefix = match.captured(1);
    static const QRegularExpression curatorRe(QStringLiteral("^_c_[0-9a-fA-F-]+-(.+)$"));
    const QRegularExpressionMatch cm = curatorRe.match(prefix);
    if (cm.hasMatch()) prefix = cm.captured(1);
    if (prefixOut) *prefixOut = prefix;
    if (seqOut) *seqOut = seq;
    return true;
}

ZkEphemeralLockReport analyzeZkEphemeralAndLocks(const QVector<ZkNodeSnapshot> &nodes) {
    ZkEphemeralLockReport report;
    report.totalScanned = int(nodes.size());
    QSet<qint64> sessions;
    QMap<QString, ZkLockQueueInfo> queues;

    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto &n = nodes.at(i);
        if (n.ephemeralOwner == 0) continue;
        ++report.ephemeralCount;
        sessions.insert(n.ephemeralOwner);

        const QString normPath = normalizeZkPath(n.path);
        const QString leaf = leafNameOf(normPath);
        QString lockPrefix;
        qint64 seq = -1;
        const bool isSeq = extractZkSequenceSuffix(leaf, &lockPrefix, &seq);
        const QString sessionHex = formatSessionHex(n.ephemeralOwner);
        const QString preview = previewDataText(n.data, n.isNullData);

        report.ephemeralNodes.append(ZkEphemeralNodeInfo{
            normPath, n.ephemeralOwner, sessionHex, isSeq, lockPrefix, seq,
            n.isNullData ? 0 : int(n.data.size()), preview
        });
        if (isSeq) {
            const QString parent = parentPathOf(normPath);
            const QString key = parent + QLatin1Char('\n') + lockPrefix;
            if (!queues.contains(key))
                queues.insert(key, ZkLockQueueInfo{parent, lockPrefix, {}, {}, 0, 0, {}});
            queues[key].participants.append(
                ZkLockParticipant{normPath, leaf, seq, n.ephemeralOwner, sessionHex, false, 0, preview});
        }
    }

    report.distinctSessionCount = int(sessions.size());
    std::sort(report.ephemeralNodes.begin(), report.ephemeralNodes.end(),
              [](const ZkEphemeralNodeInfo &a, const ZkEphemeralNodeInfo &b) { return a.path < b.path; });

    for (auto it = queues.begin(); it != queues.end(); ++it) {
        auto &q = it.value();
        std::sort(q.participants.begin(), q.participants.end(),
                  [](const ZkLockParticipant &a, const ZkLockParticipant &b) {
                      return a.sequenceNumber != b.sequenceNumber ? a.sequenceNumber < b.sequenceNumber
                                                                  : a.path < b.path;
                  });
        q.totalParticipants = int(q.participants.size());
        q.waiterCount = std::max(0, q.totalParticipants - 1);
        for (int idx = 0; idx < q.totalParticipants; ++idx) {
            q.participants[idx].queuePosition = idx;
            q.participants[idx].isHolder = (idx == 0);
        }
        if (q.totalParticipants > 0) {
            q.holderPath = q.participants.at(0).path;
            q.holderSessionHex = q.participants.at(0).sessionHex;
        }
        report.lockQueues.append(q);
    }
    report.lockQueueCount = int(report.lockQueues.size());
    return report;
}

// ---------------------------------------------------------------------------
// 4. ACL Permission Matrix & CLI Script Generators
// ---------------------------------------------------------------------------

int encodeZkAclPerms(bool create, bool del, bool read, bool write, bool admin) {
    return (read ? ZkPermRead : 0) | (write ? ZkPermWrite : 0) |
           (create ? ZkPermCreate : 0) | (del ? ZkPermDelete : 0) |
           (admin ? ZkPermAdmin : 0);
}

int parseZkAclPermString(const QString &permStr) {
    const QString s = permStr.trimmed();
    if (s.isEmpty()) return 0;
    bool isNum = false;
    const int numeric = s.toInt(&isNum);
    if (isNum) return (numeric >= 0 && numeric <= ZkPermAll) ? numeric : 0;
    int mask = 0;
    const QString lower = s.toLower();
    for (int i = 0; i < int(lower.size()); ++i) {
        const char c = lower.at(i).toLatin1();
        if (c == 'r') mask |= ZkPermRead;
        else if (c == 'w') mask |= ZkPermWrite;
        else if (c == 'c') mask |= ZkPermCreate;
        else if (c == 'd') mask |= ZkPermDelete;
        else if (c == 'a') mask |= ZkPermAdmin;
    }
    return mask;
}

QString formatZkAclPermString(int perms) {
    QString out;
    if (perms & ZkPermCreate) out.append(QLatin1Char('c'));
    if (perms & ZkPermDelete) out.append(QLatin1Char('d'));
    if (perms & ZkPermRead) out.append(QLatin1Char('r'));
    if (perms & ZkPermWrite) out.append(QLatin1Char('w'));
    if (perms & ZkPermAdmin) out.append(QLatin1Char('a'));
    return out;
}

QString describeZkAclEntry(const ZkAclEntry &entry) {
    return QStringLiteral("%1:%2:%3").arg(entry.scheme, entry.id, formatZkAclPermString(entry.perms));
}

bool validateZkAclEntry(const ZkAclEntry &entry, QString *errorOut) {
    const QString scheme = entry.scheme.trimmed();
    const bool validScheme = (scheme == QLatin1String("world") || scheme == QLatin1String("ip") ||
                              scheme == QLatin1String("digest") || scheme == QLatin1String("auth"));
    if (!validScheme) {
        if (errorOut) *errorOut = trText(QStringLiteral("不支持的 ACL 方案：%1")).arg(scheme);
        return false;
    }
    if (entry.perms < 1 || entry.perms > ZkPermAll) {
        if (errorOut) *errorOut = trText(QStringLiteral("ACL 权限位必须在 1 到 31 之间（至少勾选一项权限）"));
        return false;
    }
    if (scheme == QLatin1String("world") && entry.id != QLatin1String("anyone")) {
        if (errorOut) *errorOut = trText(QStringLiteral("world 方案的主体必须为 anyone"));
        return false;
    }
    if (scheme == QLatin1String("auth") && !entry.id.isEmpty()) {
        if (errorOut) *errorOut = trText(QStringLiteral("auth 方案的主体必须留空"));
        return false;
    }
    if (scheme == QLatin1String("ip") && entry.id.trimmed().isEmpty()) {
        if (errorOut) *errorOut = trText(QStringLiteral("ip 方案需要填写 IP 或 CIDR 地址"));
        return false;
    }
    if (scheme == QLatin1String("digest") && entry.id.trimmed().isEmpty()) {
        if (errorOut) *errorOut = trText(QStringLiteral("digest 方案需要填写用户标识占位符（如 app:$ZK_DIGEST_CRED）"));
        return false;
    }
    if (containsControlChars(entry.id, false)) {
        if (errorOut) *errorOut = trText(QStringLiteral("ACL 主体包含非法控制字符"));
        return false;
    }
    return true;
}

QString buildZkSetAclCliScript(const QString &host, int port, const QString &path,
                               const QVector<ZkAclEntry> &acl, int version, bool recursive) {
    const QString endpoint = formatHostPort(host, port);
    const QString normPath = normalizeZkPath(path);
    if (!validZooKeeperPath(normPath))
        throw std::runtime_error(trText(QStringLiteral("ZooKeeper 节点路径无效")).toStdString());
    if (acl.isEmpty())
        throw std::runtime_error(trText(QStringLiteral("至少需要一项 ACL 条目")).toStdString());
    QStringList aclSpecs;
    bool needsDigestEnv = false;
    for (int i = 0; i < int(acl.size()); ++i) {
        const auto &e = acl.at(i);
        QString err;
        if (!validateZkAclEntry(e, &err)) throw std::runtime_error(err.toStdString());
        if (e.scheme == QLatin1String("digest")) needsDigestEnv = true;
        aclSpecs.append(QStringLiteral("%1:%2").arg(sanitizeDigestEntryForCli(e), formatZkAclPermString(e.perms)));
    }
    QStringList lines;
    lines.append(QStringLiteral("#!/usr/bin/env bash"));
    lines.append(QStringLiteral("set -euo pipefail"));
    if (needsDigestEnv) {
        lines.append(QStringLiteral("# Export ZK_DIGEST_CRED as 'user:base64(sha1(user:password))' before running."));
        lines.append(QStringLiteral(": \"${ZK_DIGEST_CRED:?Please set ZK_DIGEST_CRED}\""));
    }
    QString cmd = QStringLiteral("setAcl");
    if (recursive) cmd.append(QStringLiteral(" -R"));
    else if (version >= 0) cmd.append(QStringLiteral(" -v %1").arg(version));
    cmd.append(QStringLiteral(" %1 %2").arg(normPath, aclSpecs.join(QLatin1Char(','))));
    lines.append(QStringLiteral("zkCli.sh -server %1 <<'EOF'").arg(zkShellQuoteArg(endpoint)));
    if (needsDigestEnv) lines.append(QStringLiteral("addauth digest \"$ZK_DIGEST_CRED\""));
    lines.append(cmd);
    lines.append(QStringLiteral("quit"));
    lines.append(QStringLiteral("EOF"));
    return lines.join(QLatin1Char('\n'));
}

QString buildZkSetAclCommandJson(const QString &path, const QVector<ZkAclEntry> &acl,
                                 int version, const QString &confirmPath, qint64 creationZxid) {
    const QString normPath = normalizeZkPath(path);
    if (!validZooKeeperPath(normPath))
        throw std::runtime_error(trText(QStringLiteral("ZooKeeper 节点路径无效")).toStdString());
    if (acl.isEmpty() || int(acl.size()) > 64)
        throw std::runtime_error(trText(QStringLiteral("ACL 列表必须包含 1 到 64 项")).toStdString());
    if (version < 0)
        throw std::runtime_error(trText(QStringLiteral("在线 setAcl 需要指定非负版本号（version >= 0）")).toStdString());
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), QStringLiteral("setAcl"));
    obj.insert(QStringLiteral("path"), normPath);
    obj.insert(QStringLiteral("version"), version);
    obj.insert(QStringLiteral("confirm"), confirmPath.trimmed().isEmpty() ? normPath : normalizeZkPath(confirmPath));
    if (creationZxid >= 0) obj.insert(QStringLiteral("creation_zxid"), QString::number(creationZxid));
    QJsonArray arr;
    for (int i = 0; i < int(acl.size()); ++i) {
        const auto &e = acl.at(i);
        QString err;
        if (!validateZkAclEntry(e, &err)) throw std::runtime_error(err.toStdString());
        QJsonObject item;
        item.insert(QStringLiteral("scheme"), e.scheme.trimmed());
        item.insert(QStringLiteral("id"), e.scheme == QLatin1String("auth") ? QString{} : e.id);
        item.insert(QStringLiteral("permissions"), e.perms);
        arr.append(item);
    }
    obj.insert(QStringLiteral("acl"), arr);
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

// ---------------------------------------------------------------------------
// 5. 4-Letter-Word & Cluster Health Diagnostics
// ---------------------------------------------------------------------------

ZkMntrMetrics parseZkMntr(const QString &mntrText) {
    ZkMntrMetrics m;
    const QStringList lines = splitNonEmptyLines(mntrText);
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        int sep = line.indexOf(QLatin1Char('\t'));
        if (sep < 0) sep = line.indexOf(QLatin1Char(' '));
        if (sep <= 0) continue;
        const QString key = line.left(sep).trimmed();
        if (!key.isEmpty()) m.rawMetrics.insert(key, line.mid(sep + 1).trimmed());
    }
    if (m.rawMetrics.isEmpty()) return m;
    m.valid = m.rawMetrics.contains(QStringLiteral("zk_version")) ||
              m.rawMetrics.contains(QStringLiteral("zk_server_state")) ||
              m.rawMetrics.contains(QStringLiteral("zk_avg_latency")) ||
              m.rawMetrics.contains(QStringLiteral("zk_znode_count"));
    m.version = m.rawMetrics.value(QStringLiteral("zk_version"));
    m.serverState = m.rawMetrics.value(QStringLiteral("zk_server_state"));
    m.avgLatencyMs = qRound64(metricDouble(m.rawMetrics, QStringLiteral("zk_avg_latency"), 0.0));
    m.maxLatencyMs = metricInt64(m.rawMetrics, QStringLiteral("zk_max_latency"));
    m.minLatencyMs = metricInt64(m.rawMetrics, QStringLiteral("zk_min_latency"));
    m.packetsReceived = metricInt64(m.rawMetrics, QStringLiteral("zk_packets_received"));
    m.packetsSent = metricInt64(m.rawMetrics, QStringLiteral("zk_packets_sent"));
    m.outstandingRequests = metricInt64(m.rawMetrics, QStringLiteral("zk_outstanding_requests"));
    m.zxid = m.rawMetrics.value(QStringLiteral("zk_zxid"));
    m.nodeCount = metricInt64(m.rawMetrics, QStringLiteral("zk_znode_count"));
    m.watchCount = metricInt64(m.rawMetrics, QStringLiteral("zk_watch_count"));
    m.ephemeralsCount = metricInt64(m.rawMetrics, QStringLiteral("zk_ephemerals_count"));
    m.approximateDataSizeBytes = metricInt64(m.rawMetrics, QStringLiteral("zk_approximate_data_size"));
    m.openFdCount = metricInt64(m.rawMetrics, QStringLiteral("zk_open_file_descriptor_count"));
    m.maxFdCount = metricInt64(m.rawMetrics, QStringLiteral("zk_max_file_descriptor_count"));
    m.numAliveConnections = metricInt64(m.rawMetrics, QStringLiteral("zk_num_alive_connections"));
    m.followers = metricInt64(m.rawMetrics, QStringLiteral("zk_followers"));
    m.syncedFollowers = metricInt64(m.rawMetrics, QStringLiteral("zk_synced_followers"));
    m.pendingSyncs = metricInt64(m.rawMetrics, QStringLiteral("zk_pending_syncs"));
    if (m.maxFdCount > 0)
        m.fdUtilizationPercent = (double(m.openFdCount) * 100.0) / double(m.maxFdCount);
    return m;
}

ZkClusterHealthReport analyzeZkClusterHealth(const ZkMntrMetrics &metrics) {
    ZkClusterHealthReport report;
    report.role = roleDisplayText(metrics.serverState);
    report.fdUtilizationPercent = metrics.fdUtilizationPercent;
    if (!metrics.valid) {
        addAlert(report, ZkHealthSeverity::Warning, QStringLiteral("INVALID_MNTR"),
                 trText(QStringLiteral("未识别到有效的 mntr 指标，请确认已启用 4lw.commands.whitelist=mntr")));
        report.summary = trText(QStringLiteral("无法解析集群指标"));
        return report;
    }
    if (metrics.maxFdCount > 0 && metrics.fdUtilizationPercent >= 90.0) {
        addAlert(report, ZkHealthSeverity::Critical, QStringLiteral("FD_EXHAUSTION"),
                 trText(QStringLiteral("文件描述符使用率过高：%1%（%2 / %3）"))
                     .arg(QString::number(metrics.fdUtilizationPercent, 'f', 1))
                     .arg(metrics.openFdCount).arg(metrics.maxFdCount));
    } else if (metrics.maxFdCount > 0 && metrics.fdUtilizationPercent >= 75.0) {
        addAlert(report, ZkHealthSeverity::Warning, QStringLiteral("FD_HIGH"),
                 trText(QStringLiteral("文件描述符使用率偏高：%1%（%2 / %3）"))
                     .arg(QString::number(metrics.fdUtilizationPercent, 'f', 1))
                     .arg(metrics.openFdCount).arg(metrics.maxFdCount));
    }
    if (metrics.outstandingRequests >= 50)
        addAlert(report, ZkHealthSeverity::Critical, QStringLiteral("OUTSTANDING_CRITICAL"),
                 trText(QStringLiteral("积压请求严重：%1（可能出现 GC 停顿或磁盘阻塞）")).arg(metrics.outstandingRequests));
    else if (metrics.outstandingRequests >= 10)
        addAlert(report, ZkHealthSeverity::Warning, QStringLiteral("OUTSTANDING_HIGH"),
                 trText(QStringLiteral("积压请求偏高：%1")).arg(metrics.outstandingRequests));
    if (metrics.avgLatencyMs >= 100)
        addAlert(report, ZkHealthSeverity::Critical, QStringLiteral("LATENCY_CRITICAL"),
                 trText(QStringLiteral("平均延迟过高：%1 ms")).arg(metrics.avgLatencyMs));
    else if (metrics.avgLatencyMs >= 20)
        addAlert(report, ZkHealthSeverity::Warning, QStringLiteral("LATENCY_HIGH"),
                 trText(QStringLiteral("平均延迟偏高：%1 ms")).arg(metrics.avgLatencyMs));
    if (metrics.watchCount >= 100000)
        addAlert(report, ZkHealthSeverity::Critical, QStringLiteral("WATCH_CRITICAL"),
                 trText(QStringLiteral("Watch 数量过大：%1（注意内存与通知风暴风险）")).arg(metrics.watchCount));
    else if (metrics.watchCount >= 20000)
        addAlert(report, ZkHealthSeverity::Warning, QStringLiteral("WATCH_HIGH"),
                 trText(QStringLiteral("Watch 数量较多：%1")).arg(metrics.watchCount));
    if (metrics.approximateDataSizeBytes >= 512LL * 1024 * 1024)
        addAlert(report, ZkHealthSeverity::Warning, QStringLiteral("DATA_SIZE_LARGE"),
                 trText(QStringLiteral("近似内存数据偏大：%1")).arg(formatBytesHuman(metrics.approximateDataSizeBytes)));
    if (metrics.serverState.compare(QStringLiteral("leader"), Qt::CaseInsensitive) == 0 &&
        metrics.followers > 0 && metrics.syncedFollowers < metrics.followers)
        addAlert(report, ZkHealthSeverity::Warning, QStringLiteral("FOLLOWER_UNSYNCED"),
                 trText(QStringLiteral("存在未同步 Follower：已同步 %1 / %2"))
                     .arg(metrics.syncedFollowers).arg(metrics.followers));
    if (report.alerts.isEmpty())
        addAlert(report, ZkHealthSeverity::Ok, QStringLiteral("HEALTHY"),
                 trText(QStringLiteral("核心指标均处于正常阈值内")));
    report.summary = trText(QStringLiteral("角色：%1  ·  节点：%2  ·  Watch：%3  ·  数据：%4  ·  FD：%5%  ·  平均延迟：%6 ms"))
                         .arg(report.role).arg(metrics.nodeCount).arg(metrics.watchCount)
                         .arg(formatBytesHuman(metrics.approximateDataSizeBytes))
                         .arg(QString::number(metrics.fdUtilizationPercent, 'f', 1))
                         .arg(metrics.avgLatencyMs);
    return report;
}

ZkFourLetterSummary parseZkFourLetterOutput(const QString &word, const QString &rawText) {
    ZkFourLetterSummary out;
    out.word = word.trimmed().toLower();
    out.rawText = rawText;
    const QString trimmed = rawText.trimmed();
    if (trimmed.isEmpty()) {
        out.headline = trText(QStringLiteral("响应内容为空"));
        return out;
    }
    if (out.word == QLatin1String("ruok")) {
        out.ok = (trimmed == QLatin1String("imok"));
        out.entries.insert(QStringLiteral("ruok"), trimmed);
        out.headline = out.ok ? trText(QStringLiteral("服务响应正常（imok）"))
                              : trText(QStringLiteral("服务响应异常：%1")).arg(trimmed);
        return out;
    }
    if (out.word == QLatin1String("mntr")) {
        const ZkMntrMetrics m = parseZkMntr(trimmed);
        out.ok = m.valid;
        out.entries = m.rawMetrics;
        out.headline = m.valid
            ? trText(QStringLiteral("角色：%1，节点：%2，Watch：%3"))
                  .arg(roleDisplayText(m.serverState)).arg(m.nodeCount).arg(m.watchCount)
            : trText(QStringLiteral("未能解析 mntr 输出"));
        return out;
    }
    const QStringList lines = splitNonEmptyLines(trimmed);
    if (out.word == QLatin1String("conf")) {
        for (int i = 0; i < int(lines.size()); ++i) {
            const int eq = lines.at(i).indexOf(QLatin1Char('='));
            if (eq > 0) out.entries.insert(lines.at(i).left(eq).trimmed(), lines.at(i).mid(eq + 1).trimmed());
        }
        out.ok = !out.entries.isEmpty();
        out.headline = trText(QStringLiteral("解析到 %1 项配置参数")).arg(int(out.entries.size()));
    } else if (out.word == QLatin1String("stat") || out.word == QLatin1String("srvr")) {
        for (int i = 0; i < int(lines.size()); ++i) {
            const int colon = lines.at(i).indexOf(QLatin1Char(':'));
            if (colon > 0) out.entries.insert(lines.at(i).left(colon).trimmed(), lines.at(i).mid(colon + 1).trimmed());
        }
        out.ok = out.entries.contains(QStringLiteral("Mode")) || out.entries.contains(QStringLiteral("Zookeeper version"));
        out.headline = trText(QStringLiteral("模式：%1，节点：%2"))
                           .arg(roleDisplayText(out.entries.value(QStringLiteral("Mode"))),
                                out.entries.value(QStringLiteral("Node count"), QStringLiteral("-")));
    } else if (out.word == QLatin1String("cons")) {
        out.ok = !lines.isEmpty();
        out.entries.insert(QStringLiteral("connections"), QString::number(int(lines.size())));
        out.headline = trText(QStringLiteral("当前活跃客户端连接：%1")).arg(int(lines.size()));
    } else if (out.word == QLatin1String("wchs")) {
        out.ok = !lines.isEmpty();
        out.headline = lines.isEmpty() ? trText(QStringLiteral("无 Watch 摘要")) : lines.at(0).trimmed();
        for (int i = 0; i < int(lines.size()); ++i)
            out.entries.insert(QStringLiteral("line_%1").arg(i + 1), lines.at(i).trimmed());
    } else {
        out.ok = true;
        out.headline = trText(QStringLiteral("已接收 %1 字节响应")).arg(int(trimmed.toUtf8().size()));
    }
    return out;
}

QString buildZkFourLetterProbeScript(const QString &host, int port, const QStringList &words) {
    const QString h = host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : host.trimmed();
    if (!validateZkHost(h))
        throw std::runtime_error(trText(QStringLiteral("ZooKeeper 主机名包含非法字符")).toStdString());
    const int p = (port >= 1 && port <= 65535) ? port : 2181;
    const QStringList allowed = QStringList{
        QStringLiteral("mntr"), QStringLiteral("stat"), QStringLiteral("ruok"),
        QStringLiteral("conf"), QStringLiteral("cons"), QStringLiteral("wchs"), QStringLiteral("srvr")
    };
    QStringList selected = words.isEmpty() ? allowed : words;
    QStringList safeWords;
    for (int i = 0; i < int(selected.size()); ++i) {
        const QString w = selected.at(i).trimmed().toLower();
        if (allowed.contains(w) && !safeWords.contains(w)) safeWords.append(w);
    }
    if (safeWords.isEmpty()) safeWords.append(QStringLiteral("mntr"));
    QStringList lines = QStringList{
        QStringLiteral("#!/usr/bin/env bash"),
        QStringLiteral("set -euo pipefail"),
        QStringLiteral("ZK_HOST=%1").arg(zkShellQuoteArg(h)),
        QStringLiteral("ZK_PORT=%1").arg(p)
    };
    for (int i = 0; i < int(safeWords.size()); ++i) {
        const QString &w = safeWords.at(i);
        lines.append(QStringLiteral("echo '=== %1 ==='").arg(w));
        lines.append(QStringLiteral("printf '%1\\n' | nc -w 3 \"$ZK_HOST\" \"$ZK_PORT\"").arg(w));
    }
    return lines.join(QLatin1Char('\n'));
}

QString buildZkCliConnectScript(const QString &host, int port, const QString &chroot, bool useDigestAuth) {
    QString endpoint = formatHostPort(host, port);
    const QString trimmedChroot = chroot.trimmed();
    if (!trimmedChroot.isEmpty() && trimmedChroot != QLatin1String("/")) {
        const QString norm = normalizeZkPath(trimmedChroot);
        if (!validZooKeeperPath(norm))
            throw std::runtime_error(trText(QStringLiteral("chroot 路径无效")).toStdString());
        endpoint.append(norm);
    }
    QStringList lines = QStringList{QStringLiteral("#!/usr/bin/env bash"), QStringLiteral("set -euo pipefail")};
    if (useDigestAuth) {
        lines.append(QStringLiteral(": \"${ZK_DIGEST_CRED:?Please set ZK_DIGEST_CRED as user:password}\""));
        lines.append(QStringLiteral("zkCli.sh -server %1 <<'EOF'").arg(zkShellQuoteArg(endpoint)));
        lines.append(QStringLiteral("addauth digest \"$ZK_DIGEST_CRED\""));
        lines.append(QStringLiteral("ls /"));
        lines.append(QStringLiteral("EOF"));
    } else {
        lines.append(QStringLiteral("zkCli.sh -server %1").arg(zkShellQuoteArg(endpoint)));
    }
    return lines.join(QLatin1Char('\n'));
}

QString buildZkCleanupScript(const QString &dataDir, const QString &dataLogDir, int retainCount) {
    const QString dDir = dataDir.trimmed();
    if (dDir.isEmpty() || containsControlChars(dDir, false))
        throw std::runtime_error(trText(QStringLiteral("dataDir 路径不能为空且不能包含控制字符")).toStdString());
    const QString lDir = dataLogDir.trimmed();
    if (!lDir.isEmpty() && containsControlChars(lDir, false))
        throw std::runtime_error(trText(QStringLiteral("dataLogDir 路径包含非法控制字符")).toStdString());
    const int count = std::max(3, std::min(retainCount, 100));
    QStringList lines = QStringList{
        QStringLiteral("#!/usr/bin/env bash"),
        QStringLiteral("set -euo pipefail"),
        QStringLiteral("# Retains the latest %1 ZooKeeper snapshots and transaction logs.").arg(count)
    };
    if (lDir.isEmpty() || lDir == dDir)
        lines.append(QStringLiteral("zkCleanup.sh %1 -n %2").arg(zkShellQuoteArg(dDir)).arg(count));
    else
        lines.append(QStringLiteral("zkCleanup.sh %1 %2 -n %3")
                         .arg(zkShellQuoteArg(lDir), zkShellQuoteArg(dDir)).arg(count));
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 6. Bounded Live Driver Execution Helpers
// ---------------------------------------------------------------------------

QString buildZkReadCommandJson(const QString &operation, const QString &path) {
    const QString op = operation.trimmed();
    const QStringList allowed = QStringList{
        QStringLiteral("stat"), QStringLiteral("get"), QStringLiteral("children"),
        QStringLiteral("acl"), QStringLiteral("service"), QStringLiteral("sync")
    };
    if (!allowed.contains(op))
        throw std::runtime_error(trText(QStringLiteral("不支持的只读操作：%1")).arg(op).toStdString());
    const QString normPath = normalizeZkPath(path);
    if (!validZooKeeperPath(normPath))
        throw std::runtime_error(trText(QStringLiteral("ZooKeeper 节点路径无效")).toStdString());
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), op);
    obj.insert(QStringLiteral("path"), normPath);
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QueryResult executeZkCommand(const ConnectionProfile &profile, const QString &commandJson,
                             const Cancellation &cancel, QueryLimits limits) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = std::max(1, std::min(limits.maxRows, 1000));
        bounded.maxBytes = std::max<qint64>(1024, std::min<qint64>(limits.maxBytes, 16 * 1024 * 1024));
        bounded.maxCellBytes = std::max(256, std::min(limits.maxCellBytes, 512 * 1024));
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 ZooKeeper 会话"));
            return err;
        }
        return db->execute(commandJson, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 ZooKeeper 命令时发生未知错误"));
        return err;
    }
}

ZkNodeSnapshot parseZkStatAndGet(const QString &path, const QueryResult &statRes,
                                 const QueryResult &getRes, const QueryResult &aclRes) {
    ZkNodeSnapshot node;
    node.path = normalizeZkPath(path);
    if (!statRes.rows.isEmpty() && int(statRes.rows.at(0).size()) >= 9) {
        const auto &row = statRes.rows.at(0);
        node.version = row.at(1).toInt();
        node.numChildren = row.at(2).toInt();
        node.dataLength = row.at(3).toInt();
        node.mzxid = row.at(4).toLongLong();
        node.czxid = row.at(5).toLongLong();
        node.aversion = row.at(6).toInt();
        node.cversion = row.at(7).toInt();
        node.ephemeralOwner = row.at(8).toLongLong();
    }
    if (!getRes.rows.isEmpty() && int(getRes.rows.at(0).size()) >= 5) {
        const auto &row = getRes.rows.at(0);
        node.data = variantToBytes(row.at(1), &node.isNullData);
        node.version = row.at(2).toInt();
        node.numChildren = row.at(3).toInt();
        node.czxid = row.at(4).toLongLong();
        node.dataLength = node.isNullData ? 0 : int(node.data.size());
    }
    for (int r = 0; r < int(aclRes.rows.size()); ++r) {
        const auto &row = aclRes.rows.at(r);
        if (int(row.size()) < 3) continue;
        node.acl.append(ZkAclEntry{row.at(0).toString(), row.at(1).toString(), row.at(2).toInt()});
        if (int(row.size()) >= 4 && node.aversion == 0) node.aversion = row.at(3).toInt();
    }
    return node;
}

ZkSubtreeSnapshot collectZkSubtreeSnapshot(const ConnectionProfile &profile, const QString &rootPath,
                                           int maxNodes, int maxDepth,
                                           const Cancellation &cancel, QString *errorOut) {
    ZkSubtreeSnapshot snap;
    snap.rootPath = normalizeZkPath(rootPath);
    snap.exportedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    if (!validZooKeeperPath(snap.rootPath)) {
        if (errorOut) *errorOut = trText(QStringLiteral("ZooKeeper 节点路径无效"));
        return snap;
    }
    const int nodeCap = std::max(1, std::min(maxNodes, kMaxSnapshotNodesHard));
    const int depthCap = std::max(0, std::min(maxDepth, kMaxSnapshotDepthHard));
    const QueryLimits limits{500, 4 * 1024 * 1024, 65536};
    struct Pending { QString path; int depth = 0; };
    QVector<Pending> stack;
    stack.append(Pending{snap.rootPath, 0});
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            if (errorOut) *errorOut = trText(QStringLiteral("无法创建 ZooKeeper 会话"));
            return snap;
        }
        while (!stack.isEmpty() && int(snap.nodes.size()) < nodeCap) {
            if (cancel && cancel->load()) break;
            const Pending cur = stack.takeLast();
            const QueryResult statRes = db->execute(
                buildZkReadCommandJson(QStringLiteral("stat"), cur.path), limits, cancel);
            if (statRes.cancelled) break;
            if (!statRes.error.isEmpty()) {
                if (cur.path == snap.rootPath) {
                    if (errorOut) *errorOut = statRes.error;
                    return snap;
                }
                continue;
            }
            const QueryResult getRes = db->execute(
                buildZkReadCommandJson(QStringLiteral("get"), cur.path), limits, cancel);
            if (getRes.cancelled) break;
            const QueryResult aclRes = db->execute(
                buildZkReadCommandJson(QStringLiteral("acl"), cur.path), limits, cancel);
            if (aclRes.cancelled) break;
            const ZkNodeSnapshot node = parseZkStatAndGet(cur.path, statRes, getRes, aclRes);
            snap.nodes.append(node);
            if (cur.depth < depthCap && node.numChildren > 0 && int(snap.nodes.size()) < nodeCap) {
                const QueryResult childRes = db->execute(
                    buildZkReadCommandJson(QStringLiteral("children"), cur.path), limits, cancel);
                if (childRes.cancelled) break;
                if (childRes.error.isEmpty()) {
                    QStringList children;
                    for (int r = 0; r < int(childRes.rows.size()); ++r) {
                        if (!childRes.rows.at(r).isEmpty())
                            children.append(childRes.rows.at(r).at(0).toString());
                    }
                    children.sort();
                    for (int c = int(children.size()) - 1; c >= 0; --c)
                        stack.append(Pending{joinZkPath(cur.path, children.at(c)), cur.depth + 1});
                }
            }
        }
    } catch (const std::exception &e) {
        if (errorOut) *errorOut = QString::fromUtf8(e.what());
    }
    return snap;
}

} // namespace quesail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/consul_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxKvValueBytes = 512 * 1024;
constexpr int kMaxTxnOps = 64;
constexpr int kMaxDiffLinesPerKey = 400;

[[noreturn]] void failDba(const QString &message) {
    throw std::runtime_error(message.toUtf8().constData());
}

bool hasControlChars(const QString &text, bool allowNewlines = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (!allowNewlines && (ch == '\r' || ch == '\n'))
            return true;
        if (ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n')
            return true;
    }
    return false;
}

bool isValidUtf8Strict(const QByteArray &bytes) {
    for (int i = 0; i < int(bytes.size()); ++i) {
        const unsigned char c = static_cast<unsigned char>(bytes.at(i));
        if (c == 0)
            return false;
    }
    const QString decoded = QString::fromUtf8(bytes);
    return decoded.toUtf8() == bytes;
}

quint64 parseUnsignedField(const QJsonValue &val, const QString &fieldLabel) {
    if (val.isUndefined() || val.isNull())
        return 0;
    if (val.isString()) {
        const QString text = val.toString().trimmed();
        if (text.isEmpty())
            return 0;
        bool ok = false;
        const quint64 out = text.toULongLong(&ok);
        if (!ok)
            failDba(trText(QStringLiteral("%1 必须为无符号整数。")).arg(fieldLabel));
        return out;
    }
    if (val.isDouble()) {
        const qint64 num = quesail::jsonInteger(val, -1);
        if (num < 0)
            failDba(trText(QStringLiteral("%1 不能为负数。")).arg(fieldLabel));
        return static_cast<quint64>(num);
    }
    failDba(trText(QStringLiteral("%1 格式无效。")).arg(fieldLabel));
}

QByteArray quoteUnsignedTokens(const QByteArray &input) {
    QByteArray output;
    output.reserve(int(input.size()) + 64);
    bool quoted = false;
    bool escaped = false;
    for (int i = 0; i < int(input.size()); ++i) {
        const char c = input.at(i);
        if (quoted) {
            output.append(c);
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                quoted = false;
            continue;
        }
        if (c == '"') {
            quoted = true;
            output.append(c);
            continue;
        }
        if (c < '0' || c > '9') {
            output.append(c);
            continue;
        }
        const int begin = i;
        while (i + 1 < int(input.size()) && input.at(i + 1) >= '0' && input.at(i + 1) <= '9')
            ++i;
        const char next = (i + 1 < int(input.size())) ? input.at(i + 1) : '\0';
        const char before = begin > 0 ? input.at(begin - 1) : '\0';
        if (before == '-' || before == '.' || next == '.' || next == 'e' || next == 'E') {
            output.append(input.mid(begin, i - begin + 1));
            continue;
        }
        output.append('"');
        output.append(input.mid(begin, i - begin + 1));
        output.append('"');
    }
    return output;
}

void attachScopeFields(QJsonObject &obj,
                       const QString &dc,
                       const QString &ns,
                       const QString &partition) {
    const QString d = dc.trimmed();
    const QString n = ns.trimmed();
    const QString p = partition.trimmed();
    if (!d.isEmpty())
        obj.insert(QStringLiteral("dc"), consulDbaValidateIdentifier(d, trText(QStringLiteral("数据中心"))));
    if (!n.isEmpty())
        obj.insert(QStringLiteral("namespace"), consulDbaValidateIdentifier(n, trText(QStringLiteral("命名空间"))));
    if (!p.isEmpty())
        obj.insert(QStringLiteral("partition"), consulDbaValidateIdentifier(p, trText(QStringLiteral("分区"))));
}

QString yamlEscapeScalar(const QString &value) {
    if (value.isEmpty())
        return QStringLiteral("\"\"");
    QString out;
    out.reserve(int(value.size()) + 4);
    out.append(QLatin1Char('"'));
    for (int i = 0; i < int(value.size()); ++i) {
        const QChar c = value.at(i);
        if (c == QLatin1Char('\\'))
            out.append(QStringLiteral("\\\\"));
        else if (c == QLatin1Char('"'))
            out.append(QStringLiteral("\\\""));
        else if (c == QLatin1Char('\n'))
            out.append(QStringLiteral("\\n"));
        else if (c == QLatin1Char('\r'))
            out.append(QStringLiteral("\\r"));
        else if (c == QLatin1Char('\t'))
            out.append(QStringLiteral("\\t"));
        else
            out.append(c);
    }
    out.append(QLatin1Char('"'));
    return out;
}

QString encodeKeyForUrl(const QString &key) {
    return QString::fromLatin1(QUrl::toPercentEncoding(key, "/"));
}

QString appendQueryString(const QString &path, const QString &query) {
    if (query.isEmpty())
        return path;
    return path + (path.contains(QLatin1Char('?')) ? QLatin1Char('&') : QLatin1Char('?')) + query;
}

QString curlTokenHeader() { return QStringLiteral("-H \"X-Consul-Token: ${CONSUL_HTTP_TOKEN}\""); }

QString curlGet(const ConnectionProfile &profile, const QString &path, const QString &dc = {}) {
    const QString fullPath = appendQueryString(path, consulDbaCurlScopeQuery(dc));
    return QStringLiteral("curl -sS %1 %2").arg(curlTokenHeader(), consulDbaShellQuote(consulDbaBaseUrl(profile) + fullPath));
}

QString buildAuditScript(const ConnectionProfile &profile, const QString &comment, const QString &dc,
                         const QVector<QPair<QString, QString>> &sections, const QString &extraLine = {}) {
    const QString base = consulDbaBaseUrl(profile);
    const QString scope = consulDbaCurlScopeQuery(dc);
    QStringList lines = QStringList{
        QStringLiteral("#!/usr/bin/env bash"), QStringLiteral("set -euo pipefail"), comment,
        QStringLiteral(": \"${CONSUL_HTTP_TOKEN:?请先导出 CONSUL_HTTP_TOKEN}\"")
    };
    for (int i = 0; i < int(sections.size()); ++i) {
        if (i > 0) lines.append(QStringLiteral("echo"));
        lines.append(QStringLiteral("echo \"=== %1 ===\"").arg(sections.at(i).first));
        const QString p = sections.at(i).second;
        const QString url = consulDbaShellQuote(base + (p == QStringLiteral("/v1/catalog/datacenters") ? p : appendQueryString(p, scope)));
        lines.append(QStringLiteral("curl -sS %1 %2").arg(curlTokenHeader(), url));
    }
    if (!extraLine.isEmpty()) {
        lines.append(QStringLiteral("echo"));
        lines.append(extraLine);
    }
    return lines.join(QLatin1Char('\n'));
}

QVector<ConsulKvDiffLine> computeLineDiff(const QString &oldText, const QString &newText) {
    const QStringList oldLines = oldText.isEmpty() ? QStringList{} : oldText.split(QLatin1Char('\n'));
    const QStringList newLines = newText.isEmpty() ? QStringList{} : newText.split(QLatin1Char('\n'));
    const int n = int(oldLines.size());
    const int m = int(newLines.size());

    QVector<ConsulKvDiffLine> result;
    if (n * m > 40000 || n + m > kMaxDiffLinesPerKey) {
        int removedShown = 0;
        for (int i = 0; i < n && removedShown < kMaxDiffLinesPerKey / 2; ++i, ++removedShown)
            result.append(ConsulKvDiffLine{QLatin1Char('-'), oldLines.at(i)});
        int addedShown = 0;
        for (int j = 0; j < m && addedShown < kMaxDiffLinesPerKey / 2; ++j, ++addedShown)
            result.append(ConsulKvDiffLine{QLatin1Char('+'), newLines.at(j)});
        return result;
    }

    QVector<QVector<int>> dp(n + 1, QVector<int>(m + 1, 0));
    for (int i = n - 1; i >= 0; --i) {
        for (int j = m - 1; j >= 0; --j) {
            if (oldLines.at(i) == newLines.at(j))
                dp[i][j] = dp[i + 1][j + 1] + 1;
            else
                dp[i][j] = std::max(dp[i + 1][j], dp[i][j + 1]);
        }
    }

    int i = 0;
    int j = 0;
    while (i < n && j < m) {
        if (oldLines.at(i) == newLines.at(j)) {
            result.append(ConsulKvDiffLine{QLatin1Char(' '), oldLines.at(i)});
            ++i;
            ++j;
        } else if (dp[i + 1][j] >= dp[i][j + 1]) {
            result.append(ConsulKvDiffLine{QLatin1Char('-'), oldLines.at(i)});
            ++i;
        } else {
            result.append(ConsulKvDiffLine{QLatin1Char('+'), newLines.at(j)});
            ++j;
        }
    }
    while (i < n) {
        result.append(ConsulKvDiffLine{QLatin1Char('-'), oldLines.at(i)});
        ++i;
    }
    while (j < m) {
        result.append(ConsulKvDiffLine{QLatin1Char('+'), newLines.at(j)});
        ++j;
    }
    return result;
}

QString normalizeHealthState(const QString &raw) {
    const QString s = raw.trimmed().toLower();
    if (s == QStringLiteral("passing") || s == QStringLiteral("warning") ||
        s == QStringLiteral("critical") || s == QStringLiteral("maintenance"))
        return s;
    return QStringLiteral("critical");
}

QString makeSnapshotBaseFlags(const ConnectionProfile &profile, const ConsulSnapshotCliOptions &options) {
    QStringList flags;
    flags.append(QStringLiteral("-http-addr=%1").arg(consulDbaShellQuote(consulDbaBaseUrl(profile))));
    if (!options.datacenter.trimmed().isEmpty()) {
        flags.append(QStringLiteral("-datacenter=%1").arg(
            consulDbaShellQuote(consulDbaValidateIdentifier(options.datacenter, trText(QStringLiteral("数据中心"))))));
    }
    if (!options.caFile.trimmed().isEmpty()) {
        const QString ca = options.caFile.trimmed();
        if (hasControlChars(ca))
            failDba(trText(QStringLiteral("CA 文件路径包含无效控制字符。")));
        flags.append(QStringLiteral("-ca-file=%1").arg(consulDbaShellQuote(ca)));
    }
    if (!options.verifyTls && profile.tls)
        flags.append(QStringLiteral("-tls-skip-verify"));
    return flags.join(QLatin1Char(' '));
}

QString entryComparableValue(const ConsulKvSnapshotEntry &entry) {
    return entry.isBinary ? entry.valueBase64 : entry.value;
}

} // namespace

// ---------------------------------------------------------------------------
// Validation & Safe Formatting Helpers
// ---------------------------------------------------------------------------

QString consulDbaValidateKeyOrPrefix(const QString &path, bool allowEmpty) {
    if ((!allowEmpty && path.isEmpty()) || int(path.size()) > 8192 ||
        hasControlChars(path, false) || path.contains(QLatin1Char('\\'))) {
        failDba(trText(QStringLiteral("Consul 键或前缀路径无效。")));
    }
    const QStringList parts = path.split(QLatin1Char('/'));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString &seg = parts.at(i);
        if (seg == QStringLiteral(".") || seg == QStringLiteral("..") ||
            (seg.isEmpty() && i + 1 < int(parts.size()))) {
            failDba(trText(QStringLiteral("Consul 键路径包含无效的路径段。")));
        }
    }
    return path;
}

QString consulDbaValidateIdentifier(const QString &name, const QString &fieldLabel) {
    const QString trimmed = name.trimmed();
    static const QRegularExpression kPattern(QStringLiteral("^[a-zA-Z0-9][a-zA-Z0-9_.-]{0,127}$"));
    if (!kPattern.match(trimmed).hasMatch())
        failDba(trText(QStringLiteral("%1 格式无效，仅允许字母、数字、点、下划线和连字符。")).arg(fieldLabel));
    return trimmed;
}

QString consulDbaValidateHost(const QString &host) {
    const QString trimmed = host.trimmed();
    if (trimmed.isEmpty() || int(trimmed.size()) > 255 || hasControlChars(trimmed, false))
        failDba(trText(QStringLiteral("Consul 主机地址无效。")));
    static const QRegularExpression kHostPattern(QStringLiteral("^[a-zA-Z0-9.:\\[\\]_-]+$"));
    if (!kHostPattern.match(trimmed).hasMatch())
        failDba(trText(QStringLiteral("Consul 主机地址包含非法字符。")));
    return trimmed;
}

QString consulDbaValidateUuid(const QString &uuid, const QString &fieldLabel) {
    const QString trimmed = uuid.trimmed();
    static const QRegularExpression kUuid(
        QStringLiteral("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    if (!kUuid.match(trimmed).hasMatch())
        failDba(trText(QStringLiteral("%1 必须是有效的 UUID。")).arg(fieldLabel));
    return trimmed;
}

QString consulDbaShellQuote(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QStringLiteral("'%1'").arg(escaped);
}

QString consulDbaBaseUrl(const ConnectionProfile &profile) {
    const QString rawHost = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const QString host = consulDbaValidateHost(rawHost);
    const int port = (profile.port > 0 && profile.port <= 65535) ? profile.port : 8500;
    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const bool needsBrackets = host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['));
    const QString formattedHost = needsBrackets ? QStringLiteral("[%1]").arg(host) : host;
    return QStringLiteral("%1://%2:%3").arg(scheme, formattedHost).arg(port);
}

QString consulDbaCurlScopeQuery(const QString &dc, const QString &ns, const QString &partition) {
    QStringList parts;
    if (!dc.trimmed().isEmpty())
        parts.append(QStringLiteral("dc=%1").arg(consulDbaValidateIdentifier(dc, trText(QStringLiteral("数据中心")))));
    if (!ns.trimmed().isEmpty())
        parts.append(QStringLiteral("ns=%1").arg(consulDbaValidateIdentifier(ns, trText(QStringLiteral("命名空间")))));
    if (!partition.trimmed().isEmpty()) {
        parts.append(QStringLiteral("partition=%1").arg(
            consulDbaValidateIdentifier(partition, trText(QStringLiteral("分区")))));
    }
    return parts.join(QLatin1Char('&'));
}

// ---------------------------------------------------------------------------
// 1. KV Prefix Scanner (aligned with src/core/consul_commands.cpp)
// ---------------------------------------------------------------------------

QJsonObject buildConsulKvCommand(const QString &op, const QString &field, const QString &path, bool allowEmpty,
                                  const QString &dc, const QString &ns, const QString &partition) {
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), op);
    obj.insert(field, consulDbaValidateKeyOrPrefix(path, allowEmpty));
    attachScopeFields(obj, dc, ns, partition);
    return obj;
}

QJsonObject buildConsulKvKeysCommand(const QString &prefix, const QString &dc, const QString &ns, const QString &partition) {
    return buildConsulKvCommand(QStringLiteral("keys"), QStringLiteral("prefix"), prefix, true, dc, ns, partition);
}
QJsonObject buildConsulKvScanKeysCommand(const QString &prefix, const QString &dc, const QString &ns, const QString &partition) {
    return buildConsulKvCommand(QStringLiteral("scanKeys"), QStringLiteral("prefix"), prefix, true, dc, ns, partition);
}
QJsonObject buildConsulKvListCommand(const QString &prefix, const QString &dc, const QString &ns, const QString &partition) {
    return buildConsulKvCommand(QStringLiteral("list"), QStringLiteral("prefix"), prefix, true, dc, ns, partition);
}
QJsonObject buildConsulKvGetCommand(const QString &key, const QString &dc, const QString &ns, const QString &partition) {
    return buildConsulKvCommand(QStringLiteral("get"), QStringLiteral("key"), key, false, dc, ns, partition);
}

QJsonObject buildConsulKvPutCommand(const QString &key,
                                    const QString &value,
                                    bool isCreate,
                                    quint64 modifyIndex,
                                    quint64 flags,
                                    const QString &dc,
                                    const QString &ns,
                                    const QString &partition) {
    const QString validKey = consulDbaValidateKeyOrPrefix(key, false);
    if (int(value.toUtf8().size()) > kMaxKvValueBytes)
        failDba(trText(QStringLiteral("Consul 单个值不能超过 512 KiB。")));
    if (!isCreate && modifyIndex == 0)
        failDba(trText(QStringLiteral("更新键时必须提供非零 modifyIndex。")));

    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), isCreate ? QStringLiteral("create") : QStringLiteral("update"));
    obj.insert(QStringLiteral("key"), validKey);
    obj.insert(QStringLiteral("value"), value);
    obj.insert(QStringLiteral("flags"), QString::number(flags));
    if (!isCreate)
        obj.insert(QStringLiteral("modifyIndex"), QString::number(modifyIndex));
    attachScopeFields(obj, dc, ns, partition);
    return obj;
}

QJsonObject buildConsulKvDeleteCommand(const QString &key,
                                       quint64 modifyIndex,
                                       const QString &confirm,
                                       const QString &dc,
                                       const QString &ns,
                                       const QString &partition) {
    const QString validKey = consulDbaValidateKeyOrPrefix(key, false);
    if (modifyIndex == 0)
        failDba(trText(QStringLiteral("删除键时必须提供非零 modifyIndex。")));
    if (confirm != validKey)
        failDba(trText(QStringLiteral("请填写完整的待删除键名以确认操作。")));

    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), QStringLiteral("delete"));
    obj.insert(QStringLiteral("key"), validKey);
    obj.insert(QStringLiteral("modifyIndex"), QString::number(modifyIndex));
    obj.insert(QStringLiteral("confirm"), confirm);
    attachScopeFields(obj, dc, ns, partition);
    return obj;
}

QString buildConsulKvPutCurl(const ConnectionProfile &profile,
                             const QString &key,
                             const QString &value,
                             quint64 flags,
                             bool useCas,
                             quint64 casIndex,
                             const QString &dc) {
    const QString validKey = consulDbaValidateKeyOrPrefix(key, false);
    if (int(value.toUtf8().size()) > kMaxKvValueBytes)
        failDba(trText(QStringLiteral("Consul 单个值不能超过 512 KiB。")));
    QStringList query;
    if (flags > 0)
        query.append(QStringLiteral("flags=%1").arg(QString::number(flags)));
    if (useCas)
        query.append(QStringLiteral("cas=%1").arg(QString::number(casIndex)));
    const QString scope = consulDbaCurlScopeQuery(dc);
    if (!scope.isEmpty())
        query.append(scope);
    const QString path = appendQueryString(QStringLiteral("/v1/kv/%1").arg(encodeKeyForUrl(validKey)),
                                           query.join(QLatin1Char('&')));
    return QStringLiteral("curl -sS -X PUT %1 --data-binary %2 %3")
        .arg(curlTokenHeader(),
             consulDbaShellQuote(value),
             consulDbaShellQuote(consulDbaBaseUrl(profile) + path));
}

QString buildConsulKvDeleteCurl(const ConnectionProfile &profile,
                                const QString &key,
                                bool recurse,
                                const QString &dc) {
    const QString validKey = consulDbaValidateKeyOrPrefix(key, recurse);
    QStringList query;
    if (recurse)
        query.append(QStringLiteral("recurse=true"));
    const QString scope = consulDbaCurlScopeQuery(dc);
    if (!scope.isEmpty())
        query.append(scope);
    const QString path = appendQueryString(QStringLiteral("/v1/kv/%1").arg(encodeKeyForUrl(validKey)),
                                           query.join(QLatin1Char('&')));
    return QStringLiteral("curl -sS -X DELETE %1 %2")
        .arg(curlTokenHeader(), consulDbaShellQuote(consulDbaBaseUrl(profile) + path));
}

// ---------------------------------------------------------------------------
// 2. KV Snapshot Export / Import & Diff
// ---------------------------------------------------------------------------

ConsulKvSnapshot parseConsulKvSnapshotFromQueryResult(const QueryResult &result,
                                                      const QString &prefix,
                                                      const QString &dc) {
    ConsulKvSnapshot snapshot;
    snapshot.prefix = prefix;
    snapshot.datacenter = dc;
    snapshot.exportedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    snapshot.entries.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        if (int(row.size()) < 2)
            continue;
        ConsulKvSnapshotEntry entry;
        entry.key = row.at(0).toString();
        if (entry.key.isEmpty())
            continue;
        const QByteArray rawBytes = row.at(1).toByteArray();
        entry.valueBase64 = QString::fromLatin1(rawBytes.toBase64());
        if (isValidUtf8Strict(rawBytes)) {
            entry.isBinary = false;
            entry.value = QString::fromUtf8(rawBytes);
        } else {
            entry.isBinary = true;
        }
        if (int(row.size()) > 2)
            entry.modifyIndex = row.at(2).toULongLong();
        if (int(row.size()) > 3)
            entry.createIndex = row.at(3).toULongLong();
        if (int(row.size()) > 4)
            entry.flags = row.at(4).toULongLong();
        if (int(row.size()) > 5)
            entry.session = row.at(5).toString();
        if (int(row.size()) > 6)
            entry.lockIndex = row.at(6).toULongLong();
        snapshot.entries.append(entry);
    }
    std::sort(snapshot.entries.begin(), snapshot.entries.end(),
              [](const ConsulKvSnapshotEntry &a, const ConsulKvSnapshotEntry &b) {
                  return a.key < b.key;
              });
    return snapshot;
}

QString exportConsulKvSnapshotJson(const ConsulKvSnapshot &snapshot) {
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("quesail-consul-kv-snapshot/v1"));
    root.insert(QStringLiteral("prefix"), snapshot.prefix);
    if (!snapshot.datacenter.isEmpty())
        root.insert(QStringLiteral("datacenter"), snapshot.datacenter);
    root.insert(QStringLiteral("exportedAt"),
                snapshot.exportedAt.isEmpty()
                    ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                    : snapshot.exportedAt);

    QJsonArray items;
    for (int i = 0; i < int(snapshot.entries.size()); ++i) {
        const ConsulKvSnapshotEntry &e = snapshot.entries.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("key"), e.key);
        obj.insert(QStringLiteral("flags"), QString::number(e.flags));
        obj.insert(QStringLiteral("createIndex"), QString::number(e.createIndex));
        obj.insert(QStringLiteral("modifyIndex"), QString::number(e.modifyIndex));
        obj.insert(QStringLiteral("lockIndex"), QString::number(e.lockIndex));
        if (!e.session.isEmpty())
            obj.insert(QStringLiteral("session"), e.session);
        obj.insert(QStringLiteral("encoding"), e.isBinary ? QStringLiteral("base64") : QStringLiteral("utf8"));
        if (e.isBinary) {
            obj.insert(QStringLiteral("valueBase64"),
                       e.valueBase64.isEmpty()
                           ? QString::fromLatin1(e.value.toUtf8().toBase64())
                           : e.valueBase64);
        } else {
            obj.insert(QStringLiteral("value"), e.value);
            if (!e.valueBase64.isEmpty())
                obj.insert(QStringLiteral("valueBase64"), e.valueBase64);
        }
        items.append(obj);
    }
    root.insert(QStringLiteral("entries"), items);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QString exportConsulKvSnapshotYaml(const ConsulKvSnapshot &snapshot) {
    QStringList lines;
    lines.append(QStringLiteral("format: %1").arg(yamlEscapeScalar(QStringLiteral("quesail-consul-kv-snapshot/v1"))));
    lines.append(QStringLiteral("prefix: %1").arg(yamlEscapeScalar(snapshot.prefix)));
    if (!snapshot.datacenter.isEmpty())
        lines.append(QStringLiteral("datacenter: %1").arg(yamlEscapeScalar(snapshot.datacenter)));
    if (!snapshot.exportedAt.isEmpty())
        lines.append(QStringLiteral("exportedAt: %1").arg(yamlEscapeScalar(snapshot.exportedAt)));
    if (snapshot.entries.isEmpty()) {
        lines.append(QStringLiteral("entries: []"));
        return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    }
    lines.append(QStringLiteral("entries:"));
    for (int i = 0; i < int(snapshot.entries.size()); ++i) {
        const ConsulKvSnapshotEntry &e = snapshot.entries.at(i);
        lines.append(QStringLiteral("  - key: %1").arg(yamlEscapeScalar(e.key)));
        lines.append(QStringLiteral("    encoding: %1").arg(e.isBinary ? QStringLiteral("base64") : QStringLiteral("utf8")));
        if (e.isBinary)
            lines.append(QStringLiteral("    valueBase64: %1").arg(yamlEscapeScalar(e.valueBase64)));
        else
            lines.append(QStringLiteral("    value: %1").arg(yamlEscapeScalar(e.value)));
        lines.append(QStringLiteral("    flags: %1").arg(QString::number(e.flags)));
        lines.append(QStringLiteral("    modifyIndex: %1").arg(QString::number(e.modifyIndex)));
        if (e.createIndex > 0)
            lines.append(QStringLiteral("    createIndex: %1").arg(QString::number(e.createIndex)));
        if (e.lockIndex > 0)
            lines.append(QStringLiteral("    lockIndex: %1").arg(QString::number(e.lockIndex)));
        if (!e.session.isEmpty())
            lines.append(QStringLiteral("    session: %1").arg(yamlEscapeScalar(e.session)));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

ConsulKvSnapshot parseConsulKvSnapshotJson(const QString &jsonText) {
    const QByteArray raw = jsonText.trimmed().toUtf8();
    if (raw.isEmpty())
        failDba(trText(QStringLiteral("KV 快照 JSON 不能为空。")));

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(quoteUnsignedTokens(raw), &err);
    if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray()))
        failDba(trText(QStringLiteral("KV 快照 JSON 解析失败：%1")).arg(err.errorString()));

    ConsulKvSnapshot snapshot;
    QJsonArray items;
    if (doc.isArray()) {
        // Raw Consul /v1/kv/?recurse=true JSON array
        items = doc.array();
    } else {
        const QJsonObject root = doc.object();
        snapshot.prefix = root.value(QStringLiteral("prefix")).toString();
        snapshot.datacenter = root.value(QStringLiteral("datacenter")).toString();
        snapshot.exportedAt = root.value(QStringLiteral("exportedAt")).toString();
        if (!root.value(QStringLiteral("entries")).isArray())
            failDba(trText(QStringLiteral("KV 快照 JSON 缺少 entries 数组。")));
        items = root.value(QStringLiteral("entries")).toArray();
    }

    snapshot.entries.reserve(int(items.size()));
    for (int i = 0; i < int(items.size()); ++i) {
        const QJsonObject obj = items.at(i).toObject();
        if (obj.isEmpty()) continue;
        ConsulKvSnapshotEntry entry;
        const bool rawItem = obj.contains(QStringLiteral("Key"));
        entry.key = obj.value(rawItem ? QStringLiteral("Key") : QStringLiteral("key")).toString();
        if (entry.key.isEmpty()) failDba(trText(QStringLiteral("KV 快照第 %1 项缺少有效键名。")).arg(i + 1));
        entry.flags = parseUnsignedField(obj.value(rawItem ? QStringLiteral("Flags") : QStringLiteral("flags")), QStringLiteral("Flags"));
        entry.createIndex = parseUnsignedField(obj.value(rawItem ? QStringLiteral("CreateIndex") : QStringLiteral("createIndex")), QStringLiteral("CreateIndex"));
        entry.modifyIndex = parseUnsignedField(obj.value(rawItem ? QStringLiteral("ModifyIndex") : QStringLiteral("modifyIndex")), QStringLiteral("ModifyIndex"));
        entry.lockIndex = parseUnsignedField(obj.value(rawItem ? QStringLiteral("LockIndex") : QStringLiteral("lockIndex")), QStringLiteral("LockIndex"));
        entry.session = obj.value(rawItem ? QStringLiteral("Session") : QStringLiteral("session")).toString();
        if (rawItem) {
            const QJsonValue val = obj.value(QStringLiteral("Value"));
            if (!val.isNull() && !val.isUndefined()) {
                entry.valueBase64 = val.toString();
                const QByteArray decoded = QByteArray::fromBase64(entry.valueBase64.toLatin1());
                entry.isBinary = !isValidUtf8Strict(decoded);
                if (!entry.isBinary) entry.value = QString::fromUtf8(decoded);
            }
        } else if (obj.value(QStringLiteral("encoding")).toString().toLower() == QStringLiteral("base64")) {
            entry.isBinary = true;
            entry.valueBase64 = obj.value(QStringLiteral("valueBase64")).toString();
            const QByteArray decoded = QByteArray::fromBase64(entry.valueBase64.toLatin1());
            if (isValidUtf8Strict(decoded)) entry.value = QString::fromUtf8(decoded);
        } else {
            entry.value = obj.value(QStringLiteral("value")).toString();
            entry.valueBase64 = obj.value(QStringLiteral("valueBase64")).toString();
            if (entry.valueBase64.isEmpty()) entry.valueBase64 = QString::fromLatin1(entry.value.toUtf8().toBase64());
        }
        snapshot.entries.append(entry);
    }

    std::sort(snapshot.entries.begin(), snapshot.entries.end(),
              [](const ConsulKvSnapshotEntry &a, const ConsulKvSnapshotEntry &b) {
                  return a.key < b.key;
              });
    return snapshot;
}

ConsulKvDiffReport diffConsulKvSnapshots(const ConsulKvSnapshot &baseline,
                                         const ConsulKvSnapshot &target,
                                         bool includeUnchanged) {
    QMap<QString, ConsulKvSnapshotEntry> baseMap;
    QMap<QString, ConsulKvSnapshotEntry> targetMap;
    QSet<QString> keySet;
    for (int i = 0; i < int(baseline.entries.size()); ++i) {
        const auto &e = baseline.entries.at(i);
        baseMap.insert(e.key, e);
        keySet.insert(e.key);
    }
    for (int i = 0; i < int(target.entries.size()); ++i) {
        const auto &e = target.entries.at(i);
        targetMap.insert(e.key, e);
        keySet.insert(e.key);
    }

    QStringList sortedKeys = keySet.values();
    sortedKeys.sort();

    ConsulKvDiffReport report;
    for (int i = 0; i < int(sortedKeys.size()); ++i) {
        const QString &key = sortedKeys.at(i);
        const bool inBase = baseMap.contains(key), inTarget = targetMap.contains(key);
        ConsulKvDiffEntry diff;
        diff.key = key;
        if (!inBase && inTarget) {
            const auto &t = targetMap.value(key);
            diff.kind = ConsulKvDiffKind::Added; diff.newValue = entryComparableValue(t);
            diff.newFlags = t.flags; diff.isBinary = t.isBinary;
            const QStringList lines = diff.newValue.isEmpty() ? QStringList{} : diff.newValue.split(QLatin1Char('\n'));
            for (int l = 0; l < int(lines.size()); ++l) diff.lineDiff.append(ConsulKvDiffLine{QLatin1Char('+'), lines.at(l)});
            ++report.added; report.entries.append(diff);
        } else if (inBase && !inTarget) {
            const auto &b = baseMap.value(key);
            diff.kind = ConsulKvDiffKind::Removed; diff.oldValue = entryComparableValue(b);
            diff.oldFlags = b.flags; diff.isBinary = b.isBinary;
            const QStringList lines = diff.oldValue.isEmpty() ? QStringList{} : diff.oldValue.split(QLatin1Char('\n'));
            for (int l = 0; l < int(lines.size()); ++l) diff.lineDiff.append(ConsulKvDiffLine{QLatin1Char('-'), lines.at(l)});
            ++report.removed; report.entries.append(diff);
        } else {
            const auto &b = baseMap.value(key), &t = targetMap.value(key);
            const QString oldVal = entryComparableValue(b), newVal = entryComparableValue(t);
            const bool valChanged = (oldVal != newVal) || (b.isBinary != t.isBinary);
            const bool flagsChanged = (b.flags != t.flags);
            if (valChanged || flagsChanged) {
                diff.kind = ConsulKvDiffKind::Modified; diff.oldValue = oldVal; diff.newValue = newVal;
                diff.oldFlags = b.flags; diff.newFlags = t.flags; diff.flagsChanged = flagsChanged;
                diff.isBinary = b.isBinary || t.isBinary;
                if (valChanged) diff.lineDiff = computeLineDiff(oldVal, newVal);
                ++report.modified; report.entries.append(diff);
            } else {
                ++report.unchanged;
                if (includeUnchanged) {
                    diff.kind = ConsulKvDiffKind::Unchanged; diff.oldValue = oldVal; diff.newValue = newVal;
                    diff.oldFlags = b.flags; diff.newFlags = t.flags;
                    report.entries.append(diff);
                }
            }
        }
    }
    return report;
}

QString formatConsulKvDiffSummary(const ConsulKvDiffReport &report) {
    return trText(QStringLiteral("新增 %1 · 删除 %2 · 修改 %3 · 未变 %4"))
        .arg(report.added)
        .arg(report.removed)
        .arg(report.modified)
        .arg(report.unchanged);
}

// ---------------------------------------------------------------------------
// 3. Atomic KV Transaction (/v1/txn)
// ---------------------------------------------------------------------------

QString buildConsulTxnPayload(const QVector<ConsulTxnKvOp> &ops) {
    if (ops.isEmpty())
        failDba(trText(QStringLiteral("事务至少需要包含一个 KV 操作。")));
    if (int(ops.size()) > kMaxTxnOps)
        failDba(trText(QStringLiteral("Consul 单次事务最多支持 %1 个操作。")).arg(kMaxTxnOps));

    static const QStringList kAllowedVerbs = QStringList{
        QStringLiteral("set"),
        QStringLiteral("cas"),
        QStringLiteral("lock"),
        QStringLiteral("unlock"),
        QStringLiteral("get"),
        QStringLiteral("get-tree"),
        QStringLiteral("check-session"),
        QStringLiteral("check-index"),
        QStringLiteral("check-not-exists"),
        QStringLiteral("delete"),
        QStringLiteral("delete-tree"),
        QStringLiteral("delete-cas")
    };

    QJsonArray arr;
    for (int i = 0; i < int(ops.size()); ++i) {
        const ConsulTxnKvOp &op = ops.at(i);
        const QString verb = op.verb.trimmed().toLower();
        if (!kAllowedVerbs.contains(verb))
            failDba(trText(QStringLiteral("不支持的 Consul 事务操作：%1")).arg(op.verb));

        const bool allowEmptyKey = (verb == QStringLiteral("delete-tree") || verb == QStringLiteral("get-tree"));
        const QString validKey = consulDbaValidateKeyOrPrefix(op.key, allowEmptyKey);

        QJsonObject kv;
        kv.insert(QStringLiteral("Verb"), verb);
        kv.insert(QStringLiteral("Key"), validKey);

        if (verb == QStringLiteral("set") || verb == QStringLiteral("cas") ||
            verb == QStringLiteral("lock") || verb == QStringLiteral("unlock")) {
            if (int(op.value.toUtf8().size()) > kMaxKvValueBytes)
                failDba(trText(QStringLiteral("事务中单个 KV 值不能超过 512 KiB。")));
            kv.insert(QStringLiteral("Value"), QString::fromLatin1(op.value.toUtf8().toBase64()));
            if (op.flags > 0)
                kv.insert(QStringLiteral("Flags"), static_cast<qint64>(op.flags));
        }
        if (verb == QStringLiteral("cas") || verb == QStringLiteral("delete-cas") ||
            verb == QStringLiteral("check-index")) {
            kv.insert(QStringLiteral("Index"), static_cast<qint64>(op.index));
        }

        QJsonObject entry;
        entry.insert(QStringLiteral("KV"), kv);
        arr.append(entry);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
}

QString buildConsulTxnCurl(const ConnectionProfile &profile,
                           const QVector<ConsulTxnKvOp> &ops,
                           const QString &dc) {
    const QString payload = buildConsulTxnPayload(ops);
    const QString path = appendQueryString(QStringLiteral("/v1/txn"), consulDbaCurlScopeQuery(dc));
    return QStringLiteral("curl -sS -X PUT %1 -H \"Content-Type: application/json\" --data %2 %3")
        .arg(curlTokenHeader(),
             consulDbaShellQuote(payload),
             consulDbaShellQuote(consulDbaBaseUrl(profile) + path));
}

// ---------------------------------------------------------------------------
// 4. Service Catalog & Health Checks
// ---------------------------------------------------------------------------

QVector<ConsulHealthCheck> parseConsulHealthChecks(const QString &jsonText) {
    const QByteArray raw = jsonText.trimmed().toUtf8();
    if (raw.isEmpty())
        failDba(trText(QStringLiteral("健康检查 JSON 不能为空。")));
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        failDba(trText(QStringLiteral("健康检查 JSON 解析失败：%1")).arg(err.errorString()));

    QVector<ConsulHealthCheck> out;
    const QJsonArray arr = doc.array();
    out.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        if (obj.isEmpty())
            continue;
        ConsulHealthCheck chk;
        chk.node = obj.value(QStringLiteral("Node")).toString();
        chk.checkId = obj.value(QStringLiteral("CheckID")).toString();
        chk.name = obj.value(QStringLiteral("Name")).toString();
        chk.status = normalizeHealthState(obj.value(QStringLiteral("Status")).toString());
        chk.serviceId = obj.value(QStringLiteral("ServiceID")).toString();
        chk.serviceName = obj.value(QStringLiteral("ServiceName")).toString();
        chk.output = obj.value(QStringLiteral("Output")).toString();
        chk.notes = obj.value(QStringLiteral("Notes")).toString();
        chk.type = obj.value(QStringLiteral("Type")).toString();
        out.append(chk);
    }
    return out;
}

ConsulClusterHealthReport analyzeConsulServiceHealth(const QVector<ConsulHealthCheck> &checks) {
    ConsulClusterHealthReport report;
    report.checks = checks;
    report.totalChecks = int(checks.size());

    QMap<QString, ConsulServiceHealthSummary> svcMap;
    for (int i = 0; i < int(checks.size()); ++i) {
        const ConsulHealthCheck &chk = checks.at(i);
        const QString status = normalizeHealthState(chk.status);
        const bool isPassing = (status == QStringLiteral("passing"));
        const bool isWarning = (status == QStringLiteral("warning"));
        if (isPassing) ++report.passing; else if (isWarning) ++report.warning; else ++report.critical;
        if (!isPassing) report.failingChecks.append(chk);

        const QString svcKey = chk.serviceName.trimmed().isEmpty() ? trText(QStringLiteral("(节点级检查)")) : chk.serviceName.trimmed();
        ConsulServiceHealthSummary &summary = svcMap[svcKey];
        summary.serviceName = svcKey;
        ++summary.totalChecks;
        if (isPassing) ++summary.passing; else if (isWarning) ++summary.warning; else ++summary.critical;
        if (!chk.node.isEmpty() && !summary.nodes.contains(chk.node)) summary.nodes.append(chk.node);
        if (!isPassing) summary.failingChecks.append(chk);
    }
    for (auto it = svcMap.constBegin(); it != svcMap.constEnd(); ++it) {
        const ConsulServiceHealthSummary &s = it.value();
        if (s.critical > 0) ++report.criticalServices;
        else if (s.warning > 0) ++report.degradedServices;
        else ++report.healthyServices;
        report.services.append(s);
    }
    std::sort(report.services.begin(), report.services.end(),
              [](const ConsulServiceHealthSummary &a, const ConsulServiceHealthSummary &b) {
                  if (a.critical != b.critical) return a.critical > b.critical;
                  if (a.warning != b.warning) return a.warning > b.warning;
                  return a.serviceName < b.serviceName;
              });
    return report;
}

QString buildConsulHealthChecksCurl(const ConnectionProfile &profile, const QString &serviceFilter,
                                    const QString &stateFilter, const QString &dc) {
    QString path = QStringLiteral("/v1/health/state/any");
    const QString svc = serviceFilter.trimmed();
    const QString st = stateFilter.trimmed().toLower();
    if (!svc.isEmpty()) {
        path = QStringLiteral("/v1/health/checks/%1").arg(consulDbaValidateIdentifier(svc, trText(QStringLiteral("服务名"))));
    } else if (!st.isEmpty() && st != QStringLiteral("all")) {
        static const QStringList kStates = QStringList{QStringLiteral("passing"), QStringLiteral("warning"), QStringLiteral("critical"), QStringLiteral("any")};
        if (!kStates.contains(st)) failDba(trText(QStringLiteral("不支持的健康状态过滤：%1")).arg(stateFilter));
        path = QStringLiteral("/v1/health/state/%1").arg(st);
    }
    return curlGet(profile, path, dc);
}

QString buildConsulCatalogServicesCurl(const ConnectionProfile &profile, const QString &dc) {
    return curlGet(profile, QStringLiteral("/v1/catalog/services"), dc);
}

// ---------------------------------------------------------------------------
// 5. Session & Distributed Lock
// ---------------------------------------------------------------------------

QVector<ConsulSessionInfo> parseConsulSessions(const QString &jsonText) {
    const QByteArray raw = jsonText.trimmed().toUtf8();
    if (raw.isEmpty())
        failDba(trText(QStringLiteral("Session 列表 JSON 不能为空。")));
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(quoteUnsignedTokens(raw), &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        failDba(trText(QStringLiteral("Session 列表 JSON 解析失败：%1")).arg(err.errorString()));

    QVector<ConsulSessionInfo> out;
    const QJsonArray arr = doc.array();
    out.reserve(int(arr.size()));
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        if (obj.isEmpty())
            continue;
        ConsulSessionInfo info;
        info.id = obj.value(QStringLiteral("ID")).toString();
        info.name = obj.value(QStringLiteral("Name")).toString();
        info.node = obj.value(QStringLiteral("Node")).toString();
        info.behavior = obj.value(QStringLiteral("Behavior")).toString();
        info.ttl = obj.value(QStringLiteral("TTL")).toString();
        const QJsonValue delayVal = obj.value(QStringLiteral("LockDelay"));
        if (delayVal.isString()) {
            bool ok = false;
            const quint64 nanos = delayVal.toString().toULongLong(&ok);
            info.lockDelaySec = ok ? double(nanos) / 1e9 : 0.0;
        } else {
            info.lockDelaySec = double(quesail::jsonInteger(delayVal, 0)) / 1e9;
        }
        info.createIndex = parseUnsignedField(obj.value(QStringLiteral("CreateIndex")), QStringLiteral("CreateIndex"));
        info.modifyIndex = parseUnsignedField(obj.value(QStringLiteral("ModifyIndex")), QStringLiteral("ModifyIndex"));
        const QJsonArray nodeChecks = obj.value(QStringLiteral("NodeChecks")).toArray();
        for (int j = 0; j < int(nodeChecks.size()); ++j)
            info.nodeChecks.append(nodeChecks.at(j).toString());
        const QJsonArray svcChecks = obj.value(QStringLiteral("ServiceChecks")).toArray();
        for (int j = 0; j < int(svcChecks.size()); ++j) {
            const QJsonObject sc = svcChecks.at(j).toObject();
            if (!sc.isEmpty())
                info.serviceChecks.append(sc.value(QStringLiteral("ID")).toString());
            else
                info.serviceChecks.append(svcChecks.at(j).toString());
        }
        out.append(info);
    }
    return out;
}

QString buildConsulSessionListCurl(const ConnectionProfile &profile, const QString &dc) {
    return curlGet(profile, QStringLiteral("/v1/session/list"), dc);
}
QString buildConsulSessionDestroyCurl(const ConnectionProfile &profile, const QString &sessionId, const QString &dc) {
    const QString id = consulDbaValidateUuid(sessionId, trText(QStringLiteral("Session ID")));
    const QString path = appendQueryString(QStringLiteral("/v1/session/destroy/%1").arg(id), consulDbaCurlScopeQuery(dc));
    return QStringLiteral("curl -sS -X PUT %1 %2").arg(curlTokenHeader(), consulDbaShellQuote(consulDbaBaseUrl(profile) + path));
}
QString buildConsulSessionCreateCurl(const ConnectionProfile &profile, const QString &name, const QString &node,
                                     const QString &ttl, const QString &behavior, int lockDelaySec, const QString &dc) {
    const QString beh = behavior.trimmed().toLower();
    if (beh != QStringLiteral("release") && beh != QStringLiteral("delete"))
        failDba(trText(QStringLiteral("Session 行为仅支持 release 或 delete。")));
    if (lockDelaySec < 0 || lockDelaySec > 60)
        failDba(trText(QStringLiteral("LockDelay 必须在 0 到 60 秒之间。")));
    QJsonObject body;
    if (!name.trimmed().isEmpty()) body.insert(QStringLiteral("Name"), name.trimmed());
    if (!node.trimmed().isEmpty()) body.insert(QStringLiteral("Node"), consulDbaValidateIdentifier(node, trText(QStringLiteral("节点名"))));
    if (!ttl.trimmed().isEmpty()) body.insert(QStringLiteral("TTL"), ttl.trimmed());
    body.insert(QStringLiteral("Behavior"), beh);
    body.insert(QStringLiteral("LockDelay"), QStringLiteral("%1s").arg(lockDelaySec));
    const QString payload = QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact));
    const QString path = appendQueryString(QStringLiteral("/v1/session/create"), consulDbaCurlScopeQuery(dc));
    return QStringLiteral("curl -sS -X PUT %1 -H \"Content-Type: application/json\" --data %2 %3")
        .arg(curlTokenHeader(), consulDbaShellQuote(payload), consulDbaShellQuote(consulDbaBaseUrl(profile) + path));
}
QString buildConsulLockAcquireCurl(const ConnectionProfile &profile, const QString &key,
                                   const QString &sessionId, const QString &value, const QString &dc) {
    const QString validKey = consulDbaValidateKeyOrPrefix(key, false);
    const QString id = consulDbaValidateUuid(sessionId, trText(QStringLiteral("Session ID")));
    const QString path = QStringLiteral("/v1/kv/%1?%2").arg(
        encodeKeyForUrl(validKey), appendQueryString(QStringLiteral("acquire=%1").arg(id), consulDbaCurlScopeQuery(dc)));
    return QStringLiteral("curl -sS -X PUT %1 --data-binary %2 %3")
        .arg(curlTokenHeader(), consulDbaShellQuote(value), consulDbaShellQuote(consulDbaBaseUrl(profile) + path));
}
QString buildConsulLockReleaseCurl(const ConnectionProfile &profile, const QString &key,
                                   const QString &sessionId, const QString &dc) {
    const QString validKey = consulDbaValidateKeyOrPrefix(key, false);
    const QString id = consulDbaValidateUuid(sessionId, trText(QStringLiteral("Session ID")));
    const QString path = QStringLiteral("/v1/kv/%1?%2").arg(
        encodeKeyForUrl(validKey), appendQueryString(QStringLiteral("release=%1").arg(id), consulDbaCurlScopeQuery(dc)));
    return QStringLiteral("curl -sS -X PUT %1 %2").arg(curlTokenHeader(), consulDbaShellQuote(consulDbaBaseUrl(profile) + path));
}

// 6. Intentions, ACL Quick Audit, Cluster Health & Snapshot CLI Scripts
QString buildConsulIntentionsAuditScript(const ConnectionProfile &profile, const QString &dc) {
    const QString hint = trText(QStringLiteral("echo \"=== 按源服务核对（按需替换 SERVICE_NAME）===\"\necho %1")).arg(
        consulDbaShellQuote(QStringLiteral("curl -sS -H \"X-Consul-Token: ${CONSUL_HTTP_TOKEN}\" \"%1/v1/connect/intentions/check?source=web&destination=api\"").arg(consulDbaBaseUrl(profile))));
    return buildAuditScript(profile, QStringLiteral("# Consul Service Mesh Intentions 审计（使用环境变量 CONSUL_HTTP_TOKEN）"), dc,
                            QVector<QPair<QString, QString>>{{QStringLiteral("Intentions 列表"), QStringLiteral("/v1/connect/intentions")}}, hint);
}
QString buildConsulAclAuditScript(const ConnectionProfile &profile, const QString &dc) {
    return buildAuditScript(profile, QStringLiteral("# Consul ACL 令牌/策略/角色快速审计（不包含任何 SecretID）"), dc,
                            QVector<QPair<QString, QString>>{
                                {QStringLiteral("当前令牌摘要"), QStringLiteral("/v1/acl/token/self")},
                                {QStringLiteral("ACL Tokens (AccessorID)"), QStringLiteral("/v1/acl/tokens")},
                                {QStringLiteral("ACL Policies"), QStringLiteral("/v1/acl/policies")},
                                {QStringLiteral("ACL Roles"), QStringLiteral("/v1/acl/roles")}
                            });
}
QString buildConsulClusterHealthScript(const ConnectionProfile &profile, const QString &dc) {
    return buildAuditScript(profile, QStringLiteral("# Consul 数据中心 / Raft Peers / Autopilot 健康巡检"), dc,
                            QVector<QPair<QString, QString>>{
                                {QStringLiteral("Datacenters"), QStringLiteral("/v1/catalog/datacenters")},
                                {QStringLiteral("Raft Leader"), QStringLiteral("/v1/status/leader")},
                                {QStringLiteral("Raft Peers"), QStringLiteral("/v1/status/peers")},
                                {QStringLiteral("Raft Configuration"), QStringLiteral("/v1/operator/raft/configuration")},
                                {QStringLiteral("Autopilot Health"), QStringLiteral("/v1/operator/autopilot/health")}
                            });
}
QString buildConsulSnapshotSaveCli(const ConnectionProfile &profile, const ConsulSnapshotCliOptions &options) {
    const QString path = options.snapshotPath.trimmed();
    if (path.isEmpty() || hasControlChars(path)) failDba(trText(QStringLiteral("请填写有效的快照输出路径。")));
    QStringList parts = QStringList{
        QStringLiteral("CONSUL_HTTP_TOKEN=\"${CONSUL_HTTP_TOKEN:?请先导出 CONSUL_HTTP_TOKEN}\""),
        QStringLiteral("consul snapshot save"), makeSnapshotBaseFlags(profile, options)
    };
    if (options.stale) parts.append(QStringLiteral("-stale"));
    parts.append(consulDbaShellQuote(path));
    return parts.join(QLatin1Char(' '));
}
QString buildConsulSnapshotRestoreCli(const ConnectionProfile &profile, const ConsulSnapshotCliOptions &options) {
    const QString path = options.snapshotPath.trimmed();
    if (path.isEmpty() || hasControlChars(path)) failDba(trText(QStringLiteral("请填写有效的快照文件路径。")));
    return QStringList{
        QStringLiteral("CONSUL_HTTP_TOKEN=\"${CONSUL_HTTP_TOKEN:?请先导出 CONSUL_HTTP_TOKEN}\""),
        QStringLiteral("consul snapshot restore"), makeSnapshotBaseFlags(profile, options), consulDbaShellQuote(path)
    }.join(QLatin1Char(' '));
}
QString buildConsulSnapshotInspectCli(const QString &snapshotPath) {
    const QString path = snapshotPath.trimmed();
    if (path.isEmpty() || hasControlChars(path)) failDba(trText(QStringLiteral("请填写有效的快照文件路径。")));
    return QStringLiteral("consul snapshot inspect %1").arg(consulDbaShellQuote(path));
}

// ---------------------------------------------------------------------------
// 7. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult consulDbaExecuteCommand(const ConnectionProfile &profile,
                                    const QJsonObject &command,
                                    const Cancellation &cancel,
                                    QueryLimits limits) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = std::clamp(limits.maxRows, 1, 4096);
        bounded.maxBytes = std::clamp(limits.maxBytes, qint64(1024), qint64(16 * 1024 * 1024));
        bounded.maxCellBytes = std::clamp(limits.maxCellBytes, 256, 512 * 1024);

        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 Consul 会话。"));
            return err;
        }
        const QString json = QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
        return db->execute(json, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 Consul 操作时发生未知错误。"));
        return err;
    }
}

} // namespace quesail

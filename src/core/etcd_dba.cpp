// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/etcd_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/etcd_commands.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace quesail {
namespace {

bool containsControlChars(const QString &text, bool allowNewline = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort code = text.at(i).unicode();
        if (code == 0) return true;
        if (allowNewline && (code == '\n' || code == '\r' || code == '\t')) continue;
        if (code < 0x20 || code == 0x7f) return true;
    }
    return false;
}

qint64 clampInt64(qint64 value, qint64 minVal, qint64 maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

QString compactJsonObject(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString yamlSingleQuote(const QString &text) {
    QString escaped = text;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("'") + escaped + QStringLiteral("'");
}

QString yamlBlockValue(const QString &text, int indentSpaces) {
    if (!text.contains(QLatin1Char('\n')) && !text.contains(QLatin1Char('\r'))) return yamlSingleQuote(text);
    const QString indent(indentSpaces, QLatin1Char(' '));
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QString out = QStringLiteral("|");
    for (int i = 0; i < int(lines.size()); ++i) out += QLatin1Char('\n') + indent + lines.at(i);
    return out;
}

QString formatBytesHuman(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0) return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

QString formatIdValue(const QJsonValue &val) {
    if (val.isString()) return val.toString().trimmed();
    const qint64 num = jsonInteger(val, 0);
    return num > 0 ? QString::number(num) : QString{};
}

QString formatLeaseHex(qint64 leaseId) { return QString::number(static_cast<quint64>(leaseId), 16); }

bool isEmptyOrZeroId(const QString &id) {
    const QString t = id.trimmed();
    if (t.isEmpty()) return true;
    bool ok = false, hexOk = false;
    const quint64 v = t.toULongLong(&ok, 10);
    if (ok && v == 0) return true;
    const quint64 hv = t.toULongLong(&hexOk, 16);
    return hexOk && hv == 0;
}

QStringList buildLineDiffLines(const QString &key, const QString &baseVal, const QString &targetVal) {
    QString normBase = baseVal, normTarget = targetVal;
    normBase.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normTarget.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QStringList a = normBase.split(QLatin1Char('\n'));
    const QStringList b = normTarget.split(QLatin1Char('\n'));
    const int n = int(a.size()), m = int(b.size());

    QStringList out{
        QStringLiteral("--- a/%1").arg(key),
        QStringLiteral("+++ b/%1").arg(key),
        QStringLiteral("@@ -1,%1 +1,%2 @@").arg(n).arg(m)
    };
    if (n * m <= 40000) {
        QVector<int> dp((n + 1) * (m + 1), 0);
        auto cell = [&](int i, int j) -> int & { return dp[i * (m + 1) + j]; };
        for (int i = n - 1; i >= 0; --i) {
            for (int j = m - 1; j >= 0; --j) {
                cell(i, j) = (a.at(i) == b.at(j)) ? (cell(i + 1, j + 1) + 1)
                                                  : std::max(cell(i + 1, j), cell(i, j + 1));
            }
        }
        int i = 0, j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && a.at(i) == b.at(j)) {
                out.append(QStringLiteral(" ") + a.at(i)); ++i; ++j;
            } else if (i < n && (j == m || cell(i + 1, j) >= cell(i, j + 1))) {
                out.append(QStringLiteral("-") + a.at(i)); ++i;
            } else if (j < m) {
                out.append(QStringLiteral("+") + b.at(j)); ++j;
            }
        }
    } else {
        for (int i = 0; i < n; ++i) out.append(QStringLiteral("-") + a.at(i));
        for (int j = 0; j < m; ++j) out.append(QStringLiteral("+") + b.at(j));
    }
    return out;
}

QString normalizePermission(const QString &perm) {
    const QString lower = perm.trimmed().toLower();
    if (lower == QLatin1String("read") || lower == QLatin1String("write") || lower == QLatin1String("readwrite"))
        return lower;
    throw std::runtime_error(trText(QStringLiteral("权限类型仅支持 read、write 或 readwrite")).toStdString());
}

void appendTlsPlaceholders(QStringList &args, const ConnectionProfile &profile) {
    if (!profile.tls) return;
    if (!profile.ssl.caFile.trimmed().isEmpty())
        args.append(QStringLiteral("--cacert=%1").arg(etcdDbaShellQuoteArg(profile.ssl.caFile.trimmed())));
    else
        args.append(QStringLiteral("--cacert=\"${ETCDCTL_CACERT:-/path/to/ca.crt}\""));
    if (!profile.ssl.certificateFile.trimmed().isEmpty())
        args.append(QStringLiteral("--cert=%1").arg(etcdDbaShellQuoteArg(profile.ssl.certificateFile.trimmed())));
    if (!profile.ssl.keyFile.trimmed().isEmpty())
        args.append(QStringLiteral("--key=%1").arg(etcdDbaShellQuoteArg(profile.ssl.keyFile.trimmed())));
}

QString cliCommandHeader(const ConnectionProfile &profile, bool includeAuthHint) {
    QStringList lines{QStringLiteral("export ETCDCTL_API=%1").arg(etcdDbaIsV2(profile) ? 2 : 3)};
    if (includeAuthHint && !profile.user.trimmed().isEmpty()) {
        lines.append(QStringLiteral("# %1").arg(trText(QStringLiteral("安全提示：请通过环境变量 ETCDCTL_PASSWORD 或交互提示输入密码，勿在脚本中保存明文凭据"))));
        lines.append(QStringLiteral("export ETCDCTL_USER=%1").arg(etcdDbaShellQuoteArg(profile.user.trimmed())));
        lines.append(QStringLiteral("export ETCDCTL_PASSWORD=\"${ETCDCTL_PASSWORD:-}\""));
    }
    return lines.join(QLatin1Char('\n'));
}

QString cliInvocation(const ConnectionProfile &profile) {
    QStringList args{QStringLiteral("etcdctl"), etcdDbaEndpointArg(profile)};
    appendTlsPlaceholders(args, profile);
    if (!profile.user.trimmed().isEmpty()) {
        args.append(etcdDbaIsV2(profile)
                        ? QStringLiteral("-u \"${ETCDCTL_USER}:${ETCDCTL_PASSWORD}\"")
                        : QStringLiteral("--user=\"${ETCDCTL_USER}:${ETCDCTL_PASSWORD}\""));
    }
    return args.join(QLatin1Char(' '));
}

EtcdMemberHealth parseSingleStatusObject(const QJsonObject &root, const QString &fallbackEndpoint) {
    EtcdMemberHealth m;
    const QJsonObject status = root.value(QStringLiteral("Status")).isObject()
        ? root.value(QStringLiteral("Status")).toObject() : root;
    m.endpoint = root.value(QStringLiteral("Endpoint")).toString(
        status.value(QStringLiteral("endpoint")).toString(fallbackEndpoint));
    const QJsonObject header = status.value(QStringLiteral("header")).toObject();
    m.memberId = formatIdValue(header.value(QStringLiteral("member_id")));
    m.version = status.value(QStringLiteral("version")).toString();
    m.dbSizeBytes = etcdWireInteger(status.value(QStringLiteral("dbSize")),
                                    etcdWireInteger(status.value(QStringLiteral("db_size")), 0));
    m.dbSizeInUseBytes = etcdWireInteger(status.value(QStringLiteral("dbSizeInUse")),
                                         etcdWireInteger(status.value(QStringLiteral("db_size_in_use")), 0));
    m.quotaBytes = etcdWireInteger(status.value(QStringLiteral("quota")), 0);
    m.raftTerm = etcdWireInteger(status.value(QStringLiteral("raftTerm")),
                                 etcdWireInteger(status.value(QStringLiteral("raft_term")),
                                                 etcdWireInteger(header.value(QStringLiteral("raft_term")), 0)));
    m.raftIndex = etcdWireInteger(status.value(QStringLiteral("raftIndex")),
                                  etcdWireInteger(status.value(QStringLiteral("raft_index")), 0));
    m.raftAppliedIndex = etcdWireInteger(status.value(QStringLiteral("raftAppliedIndex")),
                                         etcdWireInteger(status.value(QStringLiteral("raft_applied_index")), m.raftIndex));
    m.leaderId = formatIdValue(status.value(QStringLiteral("leader")));
    m.isLearner = status.value(QStringLiteral("isLearner")).toBool(status.value(QStringLiteral("is_learner")).toBool(false));
    m.isLeader = !isEmptyOrZeroId(m.memberId) && !isEmptyOrZeroId(m.leaderId) && m.memberId == m.leaderId;
    const QJsonArray errorsArr = status.value(QStringLiteral("errors")).toArray();
    for (int i = 0; i < int(errorsArr.size()); ++i) {
        const QString err = errorsArr.at(i).toString().trimmed();
        if (!err.isEmpty()) m.errors.append(err);
    }
    const QString singleErr = root.value(QStringLiteral("Error")).toString().trimmed();
    if (!singleErr.isEmpty()) m.errors.append(singleErr);
    return m;
}

int findColumnIndex(const QStringList &columns, const QStringList &candidates) {
    for (int i = 0; i < int(columns.size()); ++i) {
        const QString col = columns.at(i).trimmed();
        for (int j = 0; j < int(candidates.size()); ++j)
            if (col.compare(candidates.at(j), Qt::CaseInsensitive) == 0) return i;
    }
    return -1;
}

void throwError(const QString &msg) { throw std::runtime_error(msg.toStdString()); }

} // namespace

// ---------------------------------------------------------------------------
// Validation & Formatting Helpers
// ---------------------------------------------------------------------------

bool etcdDbaIsV2(const ConnectionProfile &profile) { return profile.driver == DatabaseKind::EtcdV2; }

QString etcdDbaShellQuoteArg(const QString &value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QStringLiteral("'") + escaped + QStringLiteral("'");
}

QString etcdDbaValidatePrefix(const QString &prefix) {
    if (containsControlChars(prefix, false)) throwError(trText(QStringLiteral("键前缀不能包含控制字符或换行符")));
    if (int(prefix.toUtf8().size()) > 4096) throwError(trText(QStringLiteral("键前缀长度不能超过 4096 字节")));
    return prefix;
}

QString etcdDbaValidateKey(const QString &key) {
    if (key.isEmpty()) throwError(trText(QStringLiteral("键名不能为空")));
    if (containsControlChars(key, false)) throwError(trText(QStringLiteral("键名不能包含控制字符或换行符")));
    if (int(key.toUtf8().size()) > 4096) throwError(trText(QStringLiteral("键名长度不能超过 4096 字节")));
    return key;
}

QString etcdDbaValidatePrincipal(const QString &name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty() || containsControlChars(trimmed, false) || int(trimmed.toUtf8().size()) > 128)
        throwError(trText(QStringLiteral("用户或角色名称无效（1–128 字节，且不能包含控制字符）")));
    return trimmed;
}

QString etcdDbaValidateSnapshotPath(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty() || containsControlChars(trimmed, false))
        throwError(trText(QStringLiteral("快照路径不能为空且不能包含控制字符")));
    return trimmed;
}

QString etcdDbaFormatEndpoint(const ConnectionProfile &profile) {
    const QString scheme = profile.tls ? QStringLiteral("https://") : QStringLiteral("http://");
    QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    if (containsControlChars(host, false)) throwError(trText(QStringLiteral("主机地址包含非法控制字符")));
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))) host = QStringLiteral("[%1]").arg(host);
    const int port = (profile.port > 0 && profile.port <= 65535) ? profile.port : 2379;
    return QStringLiteral("%1%2:%3").arg(scheme, host).arg(port);
}

QString etcdDbaEndpointArg(const ConnectionProfile &profile) {
    return QStringLiteral("--endpoints=%1").arg(etcdDbaShellQuoteArg(etcdDbaFormatEndpoint(profile)));
}

QString etcdDbaBuildCliPrefix(const ConnectionProfile &profile) {
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cliInvocation(profile);
}

// ---------------------------------------------------------------------------
// Everyday Command & Script Builders
// ---------------------------------------------------------------------------

QString etcdDbaBuildStatusCommand() {
    return compactJsonObject(QJsonObject{{QStringLiteral("operation"), QStringLiteral("status")}});
}

QString etcdDbaBuildMemberStatusCommand() {
    return compactJsonObject(QJsonObject{{QStringLiteral("operation"), QStringLiteral("memberStatus")}});
}

QString etcdDbaBuildHealthCommand() {
    return compactJsonObject(QJsonObject{{QStringLiteral("operation"), QStringLiteral("health")}});
}

QString etcdDbaBuildRangeCommand(const QString &prefix, bool keysOnly, qint64 revision, const QString &afterB64) {
    const QString validPrefix = etcdDbaValidatePrefix(prefix);
    if (revision < 0) throwError(trText(QStringLiteral("Revision 不能为负数")));
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), keysOnly ? QStringLiteral("keys") : QStringLiteral("prefix"));
    obj.insert(QStringLiteral("prefix"), validPrefix);
    if (revision > 0) obj.insert(QStringLiteral("revision"), QString::number(revision));
    if (!afterB64.trimmed().isEmpty()) {
        if (containsControlChars(afterB64, false)) throwError(trText(QStringLiteral("分页游标包含非法字符")));
        obj.insert(QStringLiteral("after_b64"), afterB64.trimmed());
    }
    return compactJsonObject(obj);
}

QString etcdDbaBuildGetCommand(const QString &key, qint64 revision) {
    const QString validKey = etcdDbaValidateKey(key);
    if (revision < 0) throwError(trText(QStringLiteral("Revision 不能为负数")));
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), QStringLiteral("get"));
    obj.insert(QStringLiteral("key"), validKey);
    if (revision > 0) obj.insert(QStringLiteral("revision"), QString::number(revision));
    return compactJsonObject(obj);
}

QString etcdDbaBuildPutCommand(const QString &key, const QString &value, qint64 expectedModRevision, qint64 leaseId) {
    const QString validKey = etcdDbaValidateKey(key);
    if (int(value.toUtf8().size()) > 1024 * 1024) throwError(trText(QStringLiteral("单个键值大小不能超过 1 MiB")));
    if (expectedModRevision < 0 || leaseId < 0) throwError(trText(QStringLiteral("Revision 和 Lease ID 不能为负数")));
    QJsonObject obj;
    if (expectedModRevision > 0) {
        obj.insert(QStringLiteral("operation"), QStringLiteral("update"));
        obj.insert(QStringLiteral("expected_revision"), QString::number(expectedModRevision));
    } else {
        obj.insert(QStringLiteral("operation"), QStringLiteral("create"));
    }
    obj.insert(QStringLiteral("key"), validKey);
    obj.insert(QStringLiteral("value"), value);
    if (leaseId > 0) obj.insert(QStringLiteral("lease"), QString::number(leaseId));
    return compactJsonObject(obj);
}

QString etcdDbaBuildDeleteCommand(const QString &key, qint64 expectedModRevision) {
    const QString validKey = etcdDbaValidateKey(key);
    if (expectedModRevision < 1) throwError(trText(QStringLiteral("删除命令要求提供大于 0 的 expected_revision")));
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), QStringLiteral("delete"));
    obj.insert(QStringLiteral("key"), validKey);
    obj.insert(QStringLiteral("expected_revision"), QString::number(expectedModRevision));
    obj.insert(QStringLiteral("confirm"), validKey);
    return compactJsonObject(obj);
}

QString etcdDbaBuildWatchCommand(const QString &target, bool prefix, qint64 startRevision) {
    const QString validTarget = prefix ? etcdDbaValidatePrefix(target) : etcdDbaValidateKey(target);
    if (startRevision < 0) throwError(trText(QStringLiteral("起始 Revision 不能为负数")));
    QJsonObject obj;
    obj.insert(QStringLiteral("operation"), QStringLiteral("watch"));
    obj.insert(prefix ? QStringLiteral("prefix") : QStringLiteral("key"), validTarget);
    if (startRevision > 0) obj.insert(QStringLiteral("revision"), QString::number(startRevision));
    return compactJsonObject(obj);
}

QString etcdDbaBuildRollbackPutCommand(const QString &key, const QString &valueAtRevision, qint64 currentModRevision) {
    return etcdDbaBuildPutCommand(key, valueAtRevision, currentModRevision, 0);
}

QString etcdDbaBuildScanCli(const ConnectionProfile &profile, const QString &prefix, bool keysOnly, qint64 revision) {
    const QString validPrefix = etcdDbaValidatePrefix(prefix);
    if (revision < 0) throwError(trText(QStringLiteral("Revision 不能为负数")));
    if (etcdDbaIsV2(profile)) {
        const QString path = validPrefix.isEmpty() ? QStringLiteral("/") : validPrefix;
        return QStringLiteral("%1\n# %2\n%3 ls --recursive %4")
            .arg(cliCommandHeader(profile, true),
                 trText(QStringLiteral("提示：etcd v2 不支持 MVCC 历史 revision 与租约机制，仅支持 ls/get 递归浏览")),
                 cliInvocation(profile), etcdDbaShellQuoteArg(path));
    }
    QString cmd = cliInvocation(profile) + QStringLiteral(" get --prefix");
    if (keysOnly) cmd += QStringLiteral(" --keys-only");
    if (revision > 0) cmd += QStringLiteral(" --rev=%1").arg(revision);
    cmd += QLatin1Char(' ') + etcdDbaShellQuoteArg(validPrefix);
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cmd;
}

QString etcdDbaBuildHistoryInspectScript(const ConnectionProfile &profile, const QString &key,
                                         qint64 startRevision, qint64 endRevision) {
    const QString validKey = etcdDbaValidateKey(key);
    if (startRevision < 1 || (endRevision > 0 && endRevision < startRevision))
        throwError(trText(QStringLiteral("Revision 区间无效：起始必须 >= 1 且结束 >= 起始")));
    if (etcdDbaIsV2(profile)) {
        return QStringLiteral("# %1\n%2\n%3 get %4")
            .arg(trText(QStringLiteral("etcd v2 不支持 MVCC 历史 revision 回溯，仅能读取当前键状态")),
                 cliCommandHeader(profile, true), cliInvocation(profile), etcdDbaShellQuoteArg(validKey));
    }
    QStringList lines{
        cliCommandHeader(profile, true),
        QStringLiteral("# %1").arg(trText(QStringLiteral("读取指定键在目标 Revision 的历史快照"))),
        QStringLiteral("%1 get --rev=%2 %3").arg(cliInvocation(profile)).arg(startRevision).arg(etcdDbaShellQuoteArg(validKey))
    };
    if (endRevision > startRevision) {
        const qint64 cappedEnd = startRevision + std::min<qint64>(endRevision - startRevision, 50);
        lines.append(QStringLiteral("for rev in $(seq %1 %2); do").arg(startRevision).arg(cappedEnd));
        lines.append(QStringLiteral("  echo \"=== rev=${rev} ===\""));
        lines.append(QStringLiteral("  %1 get --rev=\"${rev}\" --print-value-only %2 || true")
                         .arg(cliInvocation(profile), etcdDbaShellQuoteArg(validKey)));
        lines.append(QStringLiteral("done"));
    }
    return lines.join(QLatin1Char('\n'));
}

QString etcdDbaBuildRollbackScript(const ConnectionProfile &profile, const QString &key,
                                    const QString &valueAtRevision, qint64 targetRevision) {
    const QString validKey = etcdDbaValidateKey(key);
    if (targetRevision < 1) throwError(trText(QStringLiteral("目标回滚 Revision 必须 >= 1")));
    if (etcdDbaIsV2(profile)) {
        return QStringLiteral("# %1\n%2\n%3 set %4 %5")
            .arg(trText(QStringLiteral("etcd v2 回滚脚本：直接使用 set 覆盖当前值")),
                 cliCommandHeader(profile, true), cliInvocation(profile),
                 etcdDbaShellQuoteArg(validKey), etcdDbaShellQuoteArg(valueAtRevision));
    }
    QStringList lines{
        cliCommandHeader(profile, true),
        QStringLiteral("# %1").arg(trText(QStringLiteral("回滚键到 Revision %1（执行前请核对当前值与变更窗口）")).arg(targetRevision)),
        QStringLiteral("KEY=%1").arg(etcdDbaShellQuoteArg(validKey)),
        QStringLiteral("%1 get --rev=%2 \"$KEY\"").arg(cliInvocation(profile)).arg(targetRevision),
        QStringLiteral("VAL=\"$(%1 get --rev=%2 --print-value-only \"$KEY\")\"").arg(cliInvocation(profile)).arg(targetRevision),
        QStringLiteral("%1 put \"$KEY\" \"$VAL\"").arg(cliInvocation(profile))
    };
    if (!valueAtRevision.isEmpty()) {
        lines.append(QStringLiteral("# %1").arg(trText(QStringLiteral("离线直写备选（使用已获取的快照值）"))));
        lines.append(QStringLiteral("# %1 put %2 %3")
                         .arg(cliInvocation(profile), etcdDbaShellQuoteArg(validKey), etcdDbaShellQuoteArg(valueAtRevision)));
    }
    return lines.join(QLatin1Char('\n'));
}

QString etcdDbaBuildWatchCli(const ConnectionProfile &profile, const EtcdWatchOptions &options) {
    const QString validTarget = options.prefix ? etcdDbaValidatePrefix(options.target) : etcdDbaValidateKey(options.target);
    if (options.startRevision < 0) throwError(trText(QStringLiteral("Watch 起始 Revision 不能为负数")));
    if (etcdDbaIsV2(profile)) {
        QString cmd = cliInvocation(profile) + QStringLiteral(" watch --forever");
        if (options.prefix) cmd += QStringLiteral(" --recursive");
        if (options.startRevision > 0) cmd += QStringLiteral(" --after-index=%1").arg(options.startRevision);
        return cliCommandHeader(profile, true) + QLatin1Char('\n') + cmd + QLatin1Char(' ') + etcdDbaShellQuoteArg(validTarget);
    }
    QString cmd = cliInvocation(profile) + QStringLiteral(" watch");
    if (options.prefix) cmd += QStringLiteral(" --prefix");
    if (options.startRevision > 0) cmd += QStringLiteral(" --rev=%1").arg(options.startRevision);
    if (options.prevKv) cmd += QStringLiteral(" --prev-kv");
    if (options.progressNotify) cmd += QStringLiteral(" --progress-notify");
    if (options.interactive) cmd += QStringLiteral(" --interactive");
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cmd + QLatin1Char(' ') + etcdDbaShellQuoteArg(validTarget);
}

QString etcdDbaBuildLeaseListCli(const ConnectionProfile &profile) {
    if (etcdDbaIsV2(profile))
        return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 不支持 Lease 租约接口，请在写入键时直接指定 TTL（秒）")));
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cliInvocation(profile) + QStringLiteral(" lease list");
}

QString etcdDbaBuildLeaseCreateCli(const ConnectionProfile &profile, qint64 ttlSeconds) {
    if (ttlSeconds < 1 || ttlSeconds > 31536000) throwError(trText(QStringLiteral("Lease TTL 必须在 1 到 31536000 秒之间")));
    if (etcdDbaIsV2(profile)) {
        return QStringLiteral("# %1\n%2\n%3 set '/your/key' 'value' --ttl %4")
            .arg(trText(QStringLiteral("etcd v2 不支持独立 Lease，请在 set 命令上直接附带 --ttl")),
                 cliCommandHeader(profile, true), cliInvocation(profile)).arg(ttlSeconds);
    }
    return cliCommandHeader(profile, true) + QLatin1Char('\n')
        + cliInvocation(profile) + QStringLiteral(" lease grant %1").arg(ttlSeconds);
}

QString etcdDbaBuildLeaseKeepAliveCli(const ConnectionProfile &profile, qint64 leaseId, bool once) {
    if (leaseId <= 0) throwError(trText(QStringLiteral("Lease ID 必须为正整数")));
    if (etcdDbaIsV2(profile))
        return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 不支持 Lease keep-alive，请使用 refresh=true 重新 PUT 续期")));
    QString cmd = cliInvocation(profile) + QStringLiteral(" lease keep-alive");
    if (once) cmd += QStringLiteral(" --once");
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cmd + QLatin1Char(' ') + formatLeaseHex(leaseId);
}

QString etcdDbaBuildLeaseRevokeCli(const ConnectionProfile &profile, qint64 leaseId) {
    if (leaseId <= 0) throwError(trText(QStringLiteral("Lease ID 必须为正整数")));
    if (etcdDbaIsV2(profile))
        return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 不支持 Lease revoke，如需提前清理请直接删除对应键")));
    return cliCommandHeader(profile, true) + QLatin1Char('\n')
        + cliInvocation(profile) + QStringLiteral(" lease revoke %1").arg(formatLeaseHex(leaseId));
}

QString etcdDbaBuildLeasePutCli(const ConnectionProfile &profile, const EtcdLeaseRequest &request) {
    const QString validKey = etcdDbaValidateKey(request.key);
    if (etcdDbaIsV2(profile)) {
        if (request.ttlSeconds < 1 || request.ttlSeconds > 31536000) throwError(trText(QStringLiteral("TTL 必须在 1 到 31536000 秒之间")));
        return QStringLiteral("# %1\n%2\n%3 set %4 %5 --ttl %6")
            .arg(trText(QStringLiteral("etcd v2 键级 TTL 写入")), cliCommandHeader(profile, true),
                 cliInvocation(profile), etcdDbaShellQuoteArg(validKey), etcdDbaShellQuoteArg(request.value))
            .arg(request.ttlSeconds);
    }
    if (request.leaseId > 0) {
        return QStringLiteral("%1\n%2 put %3 %4 --lease=%5")
            .arg(cliCommandHeader(profile, true), cliInvocation(profile),
                 etcdDbaShellQuoteArg(validKey), etcdDbaShellQuoteArg(request.value), formatLeaseHex(request.leaseId));
    }
    if (request.ttlSeconds < 1 || request.ttlSeconds > 31536000) throwError(trText(QStringLiteral("Lease TTL 必须在 1 到 31536000 秒之间")));
    return QStringLiteral("%1\nLEASE_ID=\"$(%2 lease grant %3 | awk '{print $2}')\"\n%2 put %4 %5 --lease=\"$LEASE_ID\"")
        .arg(cliCommandHeader(profile, true), cliInvocation(profile)).arg(request.ttlSeconds)
        .arg(etcdDbaShellQuoteArg(validKey), etcdDbaShellQuoteArg(request.value));
}

QString etcdDbaBuildLeaseTimeToLiveCli(const ConnectionProfile &profile, qint64 leaseId, bool listKeys) {
    if (leaseId <= 0) throwError(trText(QStringLiteral("Lease ID 必须为正整数")));
    if (etcdDbaIsV2(profile)) return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 不支持 Lease timetolive 查询")));
    QString cmd = cliInvocation(profile) + QStringLiteral(" lease timetolive %1").arg(formatLeaseHex(leaseId));
    if (listKeys) cmd += QStringLiteral(" --keys");
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cmd;
}

// ---------------------------------------------------------------------------
// Snapshot Parse, Export (JSON/YAML) & Diff
// ---------------------------------------------------------------------------

QVector<EtcdKvEntry> etcdDbaParseRangeResult(const QueryResult &result) {
    QVector<EtcdKvEntry> out;
    const int keyCol = findColumnIndex(result.columns, QStringList{QStringLiteral("键"), QStringLiteral("key")});
    if (keyCol < 0) return out;
    const int valCol = findColumnIndex(result.columns, QStringList{QStringLiteral("值"), QStringLiteral("value")});
    const int modCol = findColumnIndex(result.columns, QStringList{
        QStringLiteral("修改 Revision"), QStringLiteral("mod_revision"), QStringLiteral("修改索引"), QStringLiteral("modifiedIndex")
    });
    const int createCol = findColumnIndex(result.columns, QStringList{
        QStringLiteral("创建 Revision"), QStringLiteral("create_revision"), QStringLiteral("创建索引"), QStringLiteral("createdIndex")
    });
    const int leaseCol = findColumnIndex(result.columns, QStringList{QStringLiteral("租约"), QStringLiteral("lease")});
    const int dirCol = findColumnIndex(result.columns, QStringList{QStringLiteral("目录"), QStringLiteral("dir")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        if (keyCol >= int(row.size()) || (dirCol >= 0 && dirCol < int(row.size()) && row.at(dirCol).toBool())) continue;
        EtcdKvEntry e;
        const QVariant kv = row.at(keyCol);
        if (kv.userType() == QMetaType::QByteArray) { e.key = QString::fromLatin1(kv.toByteArray().toBase64()); e.isBase64Key = true; }
        else e.key = kv.toString();
        if (valCol >= 0 && valCol < int(row.size())) {
            const QVariant vv = row.at(valCol);
            if (vv.userType() == QMetaType::QByteArray) { e.value = QString::fromLatin1(vv.toByteArray().toBase64()); e.isBase64Value = true; }
            else e.value = vv.toString();
        }
        if (modCol >= 0 && modCol < int(row.size())) e.modRevision = row.at(modCol).toLongLong();
        if (createCol >= 0 && createCol < int(row.size())) e.createRevision = row.at(createCol).toLongLong();
        if (leaseCol >= 0 && leaseCol < int(row.size())) e.leaseId = row.at(leaseCol).toLongLong();
        out.append(e);
    }
    return out;
}

QString exportEtcdSnapshotJson(const QVector<EtcdKvEntry> &entries, const QString &prefix, qint64 readRevision) {
    QJsonObject root;
    root.insert(QStringLiteral("format"), QStringLiteral("quesail-etcd-snapshot/v1"));
    root.insert(QStringLiteral("prefix"), prefix);
    root.insert(QStringLiteral("read_revision"), QString::number(std::max<qint64>(0, readRevision)));
    root.insert(QStringLiteral("count"), int(entries.size()));
    QJsonArray kvs;
    for (int i = 0; i < int(entries.size()); ++i) {
        const EtcdKvEntry &e = entries.at(i);
        QJsonObject item;
        item.insert(QStringLiteral("key"), e.key);
        item.insert(QStringLiteral("value"), e.value);
        item.insert(QStringLiteral("create_revision"), QString::number(e.createRevision));
        item.insert(QStringLiteral("mod_revision"), QString::number(e.modRevision));
        item.insert(QStringLiteral("version"), QString::number(e.version));
        item.insert(QStringLiteral("lease"), QString::number(e.leaseId));
        if (e.isBase64Key) item.insert(QStringLiteral("key_encoding"), QStringLiteral("base64"));
        if (e.isBase64Value) item.insert(QStringLiteral("value_encoding"), QStringLiteral("base64"));
        kvs.append(item);
    }
    root.insert(QStringLiteral("kvs"), kvs);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QString exportEtcdSnapshotYaml(const QVector<EtcdKvEntry> &entries, const QString &prefix, qint64 readRevision) {
    QStringList lines{
        QStringLiteral("format: quesail-etcd-snapshot/v1"),
        QStringLiteral("prefix: %1").arg(yamlSingleQuote(prefix)),
        QStringLiteral("read_revision: %1").arg(std::max<qint64>(0, readRevision)),
        QStringLiteral("count: %1").arg(int(entries.size()))
    };
    if (entries.isEmpty()) { lines.append(QStringLiteral("kvs: []")); return lines.join(QLatin1Char('\n')) + QLatin1Char('\n'); }
    lines.append(QStringLiteral("kvs:"));
    for (int i = 0; i < int(entries.size()); ++i) {
        const EtcdKvEntry &e = entries.at(i);
        lines.append(QStringLiteral("  - key: %1").arg(yamlSingleQuote(e.key)));
        lines.append(QStringLiteral("    value: %1").arg(yamlBlockValue(e.value, 6)));
        lines.append(QStringLiteral("    create_revision: %1").arg(e.createRevision));
        lines.append(QStringLiteral("    mod_revision: %1").arg(e.modRevision));
        lines.append(QStringLiteral("    version: %1").arg(e.version));
        lines.append(QStringLiteral("    lease: %1").arg(e.leaseId));
        if (e.isBase64Key) lines.append(QStringLiteral("    key_encoding: base64"));
        if (e.isBase64Value) lines.append(QStringLiteral("    value_encoding: base64"));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QVector<EtcdKvEntry> parseEtcdSnapshotJson(const QString &jsonText, QString *errorOut,
                                           QString *prefixOut, qint64 *revisionOut) {
    QVector<EtcdKvEntry> out;
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError) {
        if (errorOut) *errorOut = trText(QStringLiteral("JSON 解析失败：%1")).arg(parseErr.errorString());
        return out;
    }
    QJsonArray kvs;
    if (doc.isObject()) {
        const QJsonObject root = doc.object();
        if (prefixOut) *prefixOut = root.value(QStringLiteral("prefix")).toString();
        if (revisionOut) *revisionOut = etcdWireInteger(root.value(QStringLiteral("read_revision")), 0);
        if (root.value(QStringLiteral("kvs")).isArray()) kvs = root.value(QStringLiteral("kvs")).toArray();
        else {
            for (auto it = root.constBegin(); it != root.constEnd(); ++it) {
                EtcdKvEntry e;
                e.key = it.key();
                e.value = it.value().isString() ? it.value().toString()
                    : QString::fromUtf8(QJsonDocument::fromVariant(it.value().toVariant()).toJson(QJsonDocument::Compact));
                out.append(e);
            }
            return out;
        }
    } else if (doc.isArray()) {
        kvs = doc.array();
    } else {
        if (errorOut) *errorOut = trText(QStringLiteral("快照 JSON 根节点必须是对象或数组"));
        return out;
    }
    out.reserve(int(kvs.size()));
    for (int i = 0; i < int(kvs.size()); ++i) {
        if (!kvs.at(i).isObject()) continue;
        const QJsonObject obj = kvs.at(i).toObject();
        EtcdKvEntry e;
        e.key = obj.value(QStringLiteral("key")).toString();
        if (e.key.isEmpty()) continue;
        e.value = obj.value(QStringLiteral("value")).toString();
        e.createRevision = etcdWireInteger(obj.value(QStringLiteral("create_revision")), 0);
        e.modRevision = etcdWireInteger(obj.value(QStringLiteral("mod_revision")), 0);
        e.version = etcdWireInteger(obj.value(QStringLiteral("version")), 0);
        e.leaseId = etcdWireInteger(obj.value(QStringLiteral("lease")), 0);
        e.isBase64Key = obj.value(QStringLiteral("key_encoding")).toString() == QLatin1String("base64");
        e.isBase64Value = obj.value(QStringLiteral("value_encoding")).toString() == QLatin1String("base64");
        out.append(e);
    }
    return out;
}

EtcdSnapshotDiff diffEtcdSnapshots(const QVector<EtcdKvEntry> &baseline, const QVector<EtcdKvEntry> &target) {
    EtcdSnapshotDiff diff;
    QMap<QString, EtcdKvEntry> baseMap, targetMap;
    QSet<QString> keySet;
    for (int i = 0; i < int(baseline.size()); ++i) { baseMap.insert(baseline.at(i).key, baseline.at(i)); keySet.insert(baseline.at(i).key); }
    for (int i = 0; i < int(target.size()); ++i) { targetMap.insert(target.at(i).key, target.at(i)); keySet.insert(target.at(i).key); }
    QStringList sortedKeys = keySet.values();
    sortedKeys.sort();

    QStringList unified;
    for (int i = 0; i < int(sortedKeys.size()); ++i) {
        const QString &key = sortedKeys.at(i);
        const bool inBase = baseMap.contains(key), inTarget = targetMap.contains(key);
        if (!inBase && inTarget) {
            const EtcdKvEntry &t = targetMap.value(key);
            diff.entries.append(EtcdDiffEntry{EtcdDiffEntry::Kind::Added, key, {}, t.value, 0, t.modRevision});
            ++diff.addedCount;
            const QStringList lines = t.value.split(QLatin1Char('\n'));
            unified.append(QStringLiteral("--- /dev/null"));
            unified.append(QStringLiteral("+++ b/%1").arg(key));
            unified.append(QStringLiteral("@@ -0,0 +1,%1 @@").arg(int(lines.size())));
            for (int l = 0; l < int(lines.size()); ++l) unified.append(QStringLiteral("+") + lines.at(l));
        } else if (inBase && !inTarget) {
            const EtcdKvEntry &b = baseMap.value(key);
            diff.entries.append(EtcdDiffEntry{EtcdDiffEntry::Kind::Removed, key, b.value, {}, b.modRevision, 0});
            ++diff.removedCount;
            const QStringList lines = b.value.split(QLatin1Char('\n'));
            unified.append(QStringLiteral("--- a/%1").arg(key));
            unified.append(QStringLiteral("+++ /dev/null"));
            unified.append(QStringLiteral("@@ -1,%1 +0,0 @@").arg(int(lines.size())));
            for (int l = 0; l < int(lines.size()); ++l) unified.append(QStringLiteral("-") + lines.at(l));
        } else {
            const EtcdKvEntry &b = baseMap.value(key), &t = targetMap.value(key);
            if (b.value != t.value) {
                diff.entries.append(EtcdDiffEntry{EtcdDiffEntry::Kind::Modified, key, b.value, t.value, b.modRevision, t.modRevision});
                ++diff.modifiedCount;
                const QStringList hunk = buildLineDiffLines(key, b.value, t.value);
                for (int h = 0; h < int(hunk.size()); ++h) unified.append(hunk.at(h));
            } else {
                ++diff.unchangedCount;
            }
        }
    }
    diff.unifiedDiff = unified.join(QLatin1Char('\n'));
    return diff;
}

// ---------------------------------------------------------------------------
// DBA / Cluster Models & Health Advisor
// ---------------------------------------------------------------------------

EtcdMemberHealth etcdDbaParseMemberStatusResult(const QueryResult &result, const QString &endpoint) {
    QJsonObject obj;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        if (int(row.size()) < 2) continue;
        const QString key = row.at(0).toString().trimmed();
        const QVariant val = row.at(1);
        if (key == QLatin1String("header") || key == QLatin1String("errors")) {
            const QByteArray raw = (val.userType() == QMetaType::QByteArray) ? val.toByteArray() : val.toString().toUtf8();
            const QJsonDocument parsed = QJsonDocument::fromJson(raw);
            if (parsed.isObject()) obj.insert(key, parsed.object());
            else if (parsed.isArray()) obj.insert(key, parsed.array());
        } else {
            obj.insert(key, QJsonValue::fromVariant(val));
        }
    }
    return parseSingleStatusObject(obj, endpoint);
}

QVector<EtcdMemberHealth> etcdDbaParseEndpointStatusJson(const QString &jsonText, QString *errorOut) {
    QVector<EtcdMemberHealth> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        if (errorOut) *errorOut = trText(QStringLiteral("集群状态 JSON 解析失败：%1")).arg(err.errorString());
        return out;
    }
    if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        for (int i = 0; i < int(arr.size()); ++i)
            if (arr.at(i).isObject()) out.append(parseSingleStatusObject(arr.at(i).toObject(), {}));
    } else if (doc.isObject()) {
        out.append(parseSingleStatusObject(doc.object(), {}));
    } else if (errorOut) {
        *errorOut = trText(QStringLiteral("集群状态 JSON 根节点必须是对象或数组"));
    }
    return out;
}

QVector<EtcdAlarmEntry> etcdDbaParseAlarmsJson(const QString &jsonText, QString *errorOut) {
    QVector<EtcdAlarmEntry> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        if (errorOut) *errorOut = trText(QStringLiteral("告警 JSON 解析失败：%1")).arg(err.errorString());
        return out;
    }
    const QJsonArray arr = doc.isObject() ? doc.object().value(QStringLiteral("alarms")).toArray()
                                          : (doc.isArray() ? doc.array() : QJsonArray{});
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        if (obj.isEmpty()) continue;
        QString memberId = formatIdValue(obj.value(QStringLiteral("memberID")));
        if (memberId.isEmpty()) memberId = formatIdValue(obj.value(QStringLiteral("member_id")));
        const QString type = obj.value(QStringLiteral("alarm")).toString(
            obj.value(QStringLiteral("alarm_type")).toString(QStringLiteral("UNKNOWN")));
        out.append(EtcdAlarmEntry{memberId, type});
    }
    return out;
}

EtcdClusterHealthReport analyzeEtcdClusterHealth(const QVector<EtcdMemberHealth> &members,
                                                 const QVector<EtcdAlarmEntry> &alarms,
                                                 qint64 defaultQuotaBytes) {
    EtcdClusterHealthReport report;
    report.totalMembers = int(members.size());
    report.alarmCount = int(alarms.size());
    auto elevate = [&](EtcdClusterHealthReport::Severity lvl) {
        if (int(lvl) > int(report.severity)) report.severity = lvl;
    };
    if (members.isEmpty()) {
        elevate(EtcdClusterHealthReport::Severity::Warning);
        report.warnings.append(trText(QStringLiteral("未提供任何成员状态数据")));
        report.recommendations.append(trText(QStringLiteral("请先采集成员状态或粘贴 etcdctl endpoint status JSON")));
        return report;
    }

    qint64 minTerm = std::numeric_limits<qint64>::max(), maxTerm = 0;
    qint64 minIndex = std::numeric_limits<qint64>::max(), maxIndex = 0;
    QSet<QString> leaderIds;
    for (int i = 0; i < int(members.size()); ++i) {
        const EtcdMemberHealth &m = members.at(i);
        const QString label = !m.endpoint.isEmpty() ? m.endpoint : (m.memberId.isEmpty() ? QStringLiteral("#%1").arg(i + 1) : m.memberId);
        if (!isEmptyOrZeroId(m.leaderId)) { leaderIds.insert(m.leaderId); report.hasLeader = true; }
        if (m.isLeader) ++report.leaderCount;
        if (m.raftTerm > 0) { minTerm = std::min(minTerm, m.raftTerm); maxTerm = std::max(maxTerm, m.raftTerm); }
        if (m.raftIndex > 0) { minIndex = std::min(minIndex, m.raftIndex); maxIndex = std::max(maxIndex, m.raftIndex); }
        if (m.raftIndex > 0 && m.raftAppliedIndex >= 0 && (m.raftIndex - m.raftAppliedIndex) > 100) {
            elevate(EtcdClusterHealthReport::Severity::Warning);
            report.warnings.append(trText(QStringLiteral("成员 %1 的 raftAppliedIndex 落后 raftIndex 达 %2 条")).arg(label).arg(m.raftIndex - m.raftAppliedIndex));
        }
        const qint64 effQuota = (m.quotaBytes > 0) ? m.quotaBytes : defaultQuotaBytes;
        report.maxDbSizeBytes = std::max(report.maxDbSizeBytes, m.dbSizeBytes);
        report.maxQuotaBytes = std::max(report.maxQuotaBytes, effQuota);
        if (effQuota > 0 && m.dbSizeBytes > 0) {
            const double pct = (double(m.dbSizeBytes) * 100.0) / double(effQuota);
            report.maxQuotaUsagePercent = std::max(report.maxQuotaUsagePercent, pct);
            if (pct >= 90.0) {
                elevate(EtcdClusterHealthReport::Severity::Critical);
                report.warnings.append(trText(QStringLiteral("成员 %1 存储已达配额的 %2%（%3 / %4），极易触发 NOSPACE 告警"))
                                           .arg(label, QString::number(pct, 'f', 1), formatBytesHuman(m.dbSizeBytes), formatBytesHuman(effQuota)));
                report.recommendations.append(trText(QStringLiteral("立即执行 compact 压缩历史 revision，再逐节点执行 defrag 并检查配额")));
            } else if (pct >= 75.0) {
                elevate(EtcdClusterHealthReport::Severity::Warning);
                report.warnings.append(trText(QStringLiteral("成员 %1 存储占用偏高：%2%（%3 / %4）"))
                                           .arg(label, QString::number(pct, 'f', 1), formatBytesHuman(m.dbSizeBytes), formatBytesHuman(effQuota)));
                report.recommendations.append(trText(QStringLiteral("安排窗口执行 compact 与 defrag，必要时上调 --quota-backend-bytes")));
            }
        }
        if (m.dbSizeBytes >= 64LL * 1024 * 1024 && m.dbSizeInUseBytes > 0 && m.dbSizeBytes > m.dbSizeInUseBytes) {
            const qint64 reclaimable = m.dbSizeBytes - m.dbSizeInUseBytes;
            const double fragPct = (double(reclaimable) * 100.0) / double(m.dbSizeBytes);
            if (fragPct >= 30.0) {
                elevate(EtcdClusterHealthReport::Severity::Warning);
                report.warnings.append(trText(QStringLiteral("成员 %1 碎片率约 %2%（可回收约 %3）"))
                                           .arg(label, QString::number(fragPct, 'f', 1), formatBytesHuman(reclaimable)));
                report.recommendations.append(trText(QStringLiteral("先对非 Leader 成员逐台执行 defrag，避免同时阻塞集群")));
            }
        }
        if (!m.errors.isEmpty()) {
            elevate(EtcdClusterHealthReport::Severity::Critical);
            report.warnings.append(trText(QStringLiteral("成员 %1 存在错误：%2")).arg(label, m.errors.join(QStringLiteral("; "))));
        }
    }
    if (!report.hasLeader) {
        elevate(EtcdClusterHealthReport::Severity::Critical);
        report.warnings.append(trText(QStringLiteral("集群当前无 Raft Leader，写请求可能不可用")));
        report.recommendations.append(trText(QStringLiteral("检查成员网络连通性、法定人数（quorum）及磁盘 fsync 延迟")));
    } else if (int(leaderIds.size()) > 1) {
        elevate(EtcdClusterHealthReport::Severity::Critical);
        report.warnings.append(trText(QStringLiteral("检测到多个不同的 Leader ID（%1 个），可能存在脑裂或网络分区")).arg(int(leaderIds.size())));
    }
    if (minTerm < std::numeric_limits<qint64>::max()) report.maxRaftTermSpread = maxTerm - minTerm;
    if (report.maxRaftTermSpread > 0) {
        elevate(EtcdClusterHealthReport::Severity::Warning);
        report.warnings.append(trText(QStringLiteral("各成员 Raft Term 不一致（差值：%1），可能刚发生选举或存在滞后节点")).arg(report.maxRaftTermSpread));
    }
    if (minIndex < std::numeric_limits<qint64>::max()) report.maxRaftIndexLag = maxIndex - minIndex;
    if (report.maxRaftIndexLag > 10000) {
        elevate(EtcdClusterHealthReport::Severity::Critical);
        report.warnings.append(trText(QStringLiteral("各成员 Raft Index 差距过大（%1 条），滞后节点存在快照追赶风险")).arg(report.maxRaftIndexLag));
    } else if (report.maxRaftIndexLag > 100) {
        elevate(EtcdClusterHealthReport::Severity::Warning);
        report.warnings.append(trText(QStringLiteral("各成员 Raft Index 存在明显延迟（差值：%1 条）")).arg(report.maxRaftIndexLag));
    }
    if (!alarms.isEmpty()) {
        elevate(EtcdClusterHealthReport::Severity::Critical);
        QStringList types;
        for (int i = 0; i < int(alarms.size()); ++i) types.append(alarms.at(i).alarmType);
        report.warnings.append(trText(QStringLiteral("检测到 %1 条活跃告警：%2")).arg(int(alarms.size())).arg(types.join(QStringLiteral(", "))));
        report.recommendations.append(trText(QStringLiteral("排查告警根因（如 compact+defrag 清理 NOSPACE）后再执行 alarm disarm")));
    }
    report.recommendations.removeDuplicates();
    return report;
}

// ---------------------------------------------------------------------------
// DBA Maintenance, Alarm, Backup & RBAC Script Builders
// ---------------------------------------------------------------------------

QString etcdDbaBuildMemberListCli(const ConnectionProfile &profile) {
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cliInvocation(profile)
        + (etcdDbaIsV2(profile) ? QStringLiteral(" member list") : QStringLiteral(" member list --write-out=table"));
}

QString etcdDbaBuildEndpointStatusCli(const ConnectionProfile &profile, bool clusterWide) {
    if (etcdDbaIsV2(profile))
        return cliCommandHeader(profile, true) + QLatin1Char('\n') + cliInvocation(profile) + QStringLiteral(" cluster-health");
    QString cmd = cliInvocation(profile) + QStringLiteral(" endpoint status --write-out=json");
    if (clusterWide) cmd += QStringLiteral(" --cluster");
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cmd;
}

QString etcdDbaBuildCompactCli(const ConnectionProfile &profile, qint64 revision, bool physical) {
    if (revision < 1) throwError(trText(QStringLiteral("Compact 压缩 Revision 必须 >= 1")));
    if (etcdDbaIsV2(profile)) return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 无 MVCC compact 命令，历史事件窗口固定为 1000 条")));
    QString cmd = cliInvocation(profile) + QStringLiteral(" compact %1").arg(revision);
    if (physical) cmd += QStringLiteral(" --physical");
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cmd;
}

QString etcdDbaBuildDefragCli(const ConnectionProfile &profile, bool clusterWide) {
    if (etcdDbaIsV2(profile)) return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 不使用 bbolt，不支持 defrag 碎片整理")));
    QString cmd = cliInvocation(profile) + QStringLiteral(" defrag");
    if (clusterWide) cmd += QStringLiteral(" --cluster");
    return QStringLiteral("%1\n# %2\n%3").arg(cliCommandHeader(profile, true),
        trText(QStringLiteral("生产建议：优先逐节点对 Follower 执行 defrag，最后再处理 Leader")), cmd);
}

QString etcdDbaBuildAlarmListCli(const ConnectionProfile &profile) {
    if (etcdDbaIsV2(profile)) return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 不支持 v3 alarm 告警子系统")));
    return cliCommandHeader(profile, true) + QLatin1Char('\n') + cliInvocation(profile) + QStringLiteral(" alarm list --write-out=json");
}

QString etcdDbaBuildAlarmDisarmCli(const ConnectionProfile &profile) {
    if (etcdDbaIsV2(profile)) return QStringLiteral("# %1").arg(trText(QStringLiteral("etcd v2 不支持 v3 alarm disarm")));
    return QStringLiteral("%1\n# %2\n%3 alarm disarm").arg(cliCommandHeader(profile, true),
        trText(QStringLiteral("解除告警前请确认 NOSPACE 等根因已处理完成")), cliInvocation(profile));
}

QString etcdDbaBuildSnapshotSaveCli(const ConnectionProfile &profile, const QString &snapshotPath) {
    const QString validPath = etcdDbaValidateSnapshotPath(snapshotPath);
    if (etcdDbaIsV2(profile)) {
        return QStringLiteral("# %1\n%2\n%3 backup --data-dir='/var/lib/etcd' --backup-dir=%4")
            .arg(trText(QStringLiteral("etcd v2 使用 backup 子命令备份本地数据目录")),
                 cliCommandHeader(profile, true), cliInvocation(profile), etcdDbaShellQuoteArg(validPath));
    }
    return QStringLiteral("%1\n%2 snapshot save %3").arg(cliCommandHeader(profile, true), cliInvocation(profile), etcdDbaShellQuoteArg(validPath));
}

QString etcdDbaBuildSnapshotStatusCli(const QString &snapshotPath) {
    return QStringLiteral("export ETCDCTL_API=3\netcdutl snapshot status %1 --write-out=table")
        .arg(etcdDbaShellQuoteArg(etcdDbaValidateSnapshotPath(snapshotPath)));
}

QString etcdDbaBuildSnapshotRestoreCli(const EtcdBackupOptions &options) {
    QStringList args{QStringLiteral("etcdutl snapshot restore"), etcdDbaShellQuoteArg(etcdDbaValidateSnapshotPath(options.snapshotPath))};
    if (!options.dataDir.trimmed().isEmpty())
        args.append(QStringLiteral("--data-dir=%1").arg(etcdDbaShellQuoteArg(etcdDbaValidateSnapshotPath(options.dataDir))));
    if (!options.memberName.trimmed().isEmpty())
        args.append(QStringLiteral("--name=%1").arg(etcdDbaShellQuoteArg(options.memberName.trimmed())));
    if (!options.initialCluster.trimmed().isEmpty())
        args.append(QStringLiteral("--initial-cluster=%1").arg(etcdDbaShellQuoteArg(options.initialCluster.trimmed())));
    if (!options.initialClusterToken.trimmed().isEmpty())
        args.append(QStringLiteral("--initial-cluster-token=%1").arg(etcdDbaShellQuoteArg(options.initialClusterToken.trimmed())));
    if (!options.initialAdvertisePeerUrls.trimmed().isEmpty())
        args.append(QStringLiteral("--initial-advertise-peer-urls=%1").arg(etcdDbaShellQuoteArg(options.initialAdvertisePeerUrls.trimmed())));
    if (options.skipHashCheck) args.append(QStringLiteral("--skip-hash-check"));
    return QStringLiteral("export ETCDCTL_API=3\n# %1\n%2")
        .arg(trText(QStringLiteral("如使用旧版 etcdctl 3.4，可将 etcdutl 替换为 etcdctl")), args.join(QLatin1Char(' ')));
}

QString etcdDbaBuildRbacUserScript(const ConnectionProfile &profile, const EtcdRbacOptions &options) {
    const QString user = etcdDbaValidatePrincipal(options.userName);
    const QString inv = cliInvocation(profile);
    QStringList lines{cliCommandHeader(profile, true)};
    const bool v2 = etcdDbaIsV2(profile);
    if (options.grant) {
        if (!v2) lines.append(QStringLiteral("# %1").arg(trText(QStringLiteral("新建用户时由 etcdctl 交互式读取密码，避免命令行泄露"))));
        lines.append(QStringLiteral("%1 user add %2").arg(inv, etcdDbaShellQuoteArg(user)));
        if (!options.roleName.trimmed().isEmpty()) {
            const QString role = etcdDbaValidatePrincipal(options.roleName);
            lines.append(v2 ? QStringLiteral("%1 user grant %2 --roles %3").arg(inv, etcdDbaShellQuoteArg(user), etcdDbaShellQuoteArg(role))
                            : QStringLiteral("%1 user grant-role %2 %3").arg(inv, etcdDbaShellQuoteArg(user), etcdDbaShellQuoteArg(role)));
        }
    } else if (!options.roleName.trimmed().isEmpty()) {
        const QString role = etcdDbaValidatePrincipal(options.roleName);
        lines.append(v2 ? QStringLiteral("%1 user revoke %2 --roles %3").arg(inv, etcdDbaShellQuoteArg(user), etcdDbaShellQuoteArg(role))
                        : QStringLiteral("%1 user revoke-role %2 %3").arg(inv, etcdDbaShellQuoteArg(user), etcdDbaShellQuoteArg(role)));
    } else {
        lines.append(QStringLiteral("%1 user get %2").arg(inv, etcdDbaShellQuoteArg(user)));
    }
    return lines.join(QLatin1Char('\n'));
}

QString etcdDbaBuildRbacRoleScript(const ConnectionProfile &profile, const EtcdRbacOptions &options) {
    const QString role = etcdDbaValidatePrincipal(options.roleName);
    const QString perm = normalizePermission(options.permission);
    const QString key = options.isPrefix ? etcdDbaValidatePrefix(options.keyOrPrefix) : etcdDbaValidateKey(options.keyOrPrefix);
    const QString inv = cliInvocation(profile);
    QStringList lines{cliCommandHeader(profile, true)};
    if (etcdDbaIsV2(profile)) {
        const QString flag = (perm == QLatin1String("read")) ? QStringLiteral("--read")
            : (perm == QLatin1String("write")) ? QStringLiteral("--write") : QStringLiteral("--readwrite");
        const QString path = options.isPrefix ? (key + QLatin1Char('*')) : key;
        if (options.grant) {
            lines.append(QStringLiteral("%1 role add %2").arg(inv, etcdDbaShellQuoteArg(role)));
            lines.append(QStringLiteral("%1 role grant %2 --path %3 %4").arg(inv, etcdDbaShellQuoteArg(role), etcdDbaShellQuoteArg(path), flag));
        } else {
            lines.append(QStringLiteral("%1 role revoke %2 --path %3 %4").arg(inv, etcdDbaShellQuoteArg(role), etcdDbaShellQuoteArg(path), flag));
        }
        return lines.join(QLatin1Char('\n'));
    }
    if (options.grant) {
        lines.append(QStringLiteral("%1 role add %2").arg(inv, etcdDbaShellQuoteArg(role)));
        lines.append(QStringLiteral("%1 role grant-permission %2%3 %4 %5")
                         .arg(inv, etcdDbaShellQuoteArg(role),
                              options.isPrefix ? QStringLiteral(" --prefix=true") : QString{}, perm, etcdDbaShellQuoteArg(key)));
    } else {
        lines.append(QStringLiteral("%1 role revoke-permission %2%3 %4")
                         .arg(inv, etcdDbaShellQuoteArg(role),
                              options.isPrefix ? QStringLiteral(" --prefix=true") : QString{}, etcdDbaShellQuoteArg(key)));
    }
    return lines.join(QLatin1Char('\n'));
}

QString etcdDbaBuildMaintenanceRunbook(const ConnectionProfile &profile, qint64 compactRevision, const QString &snapshotPath) {
    QStringList sections{
        QStringLiteral("# 1. %1\n%2").arg(trText(QStringLiteral("集群状态与告警基线")), etcdDbaBuildEndpointStatusCli(profile, true)),
        QStringLiteral("# 2. %1\n%2").arg(trText(QStringLiteral("备份当前快照")), etcdDbaBuildSnapshotSaveCli(profile, snapshotPath))
    };
    if (!etcdDbaIsV2(profile) && compactRevision > 0)
        sections.append(QStringLiteral("# 3. %1\n%2").arg(trText(QStringLiteral("压缩历史 Revision")), etcdDbaBuildCompactCli(profile, compactRevision, false)));
    sections.append(QStringLiteral("# 4. %1\n%2").arg(trText(QStringLiteral("执行碎片整理")), etcdDbaBuildDefragCli(profile, true)));
    sections.append(QStringLiteral("# 5. %1\n%2\n%3").arg(trText(QStringLiteral("核对并按需解除告警")),
        etcdDbaBuildAlarmListCli(profile), etcdDbaBuildAlarmDisarmCli(profile)));
    return sections.join(QStringLiteral("\n\n"));
}

// ---------------------------------------------------------------------------
// Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult etcdDbaExecuteCommand(const ConnectionProfile &profile, const QString &commandJson,
                                  const Cancellation &cancel, QueryLimits limits) {
    if (cancel && cancel->load()) { QueryResult c; c.cancelled = true; return c; }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = int(clampInt64(limits.maxRows, 1, 500));
        bounded.maxBytes = clampInt64(limits.maxBytes, 1024, 16 * 1024 * 1024);
        bounded.maxCellBytes = int(clampInt64(limits.maxCellBytes, 256, 256 * 1024));
        auto db = connectDatabase(profile);
        if (!db) { QueryResult err; err.error = trText(QStringLiteral("无法创建 Etcd 数据库会话")); return err; }
        return db->execute(commandJson, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err; err.error = QString::fromUtf8(e.what()); return err;
    } catch (...) {
        QueryResult err; err.error = trText(QStringLiteral("执行 Etcd DBA 命令时发生未知错误")); return err;
    }
}

} // namespace quesail

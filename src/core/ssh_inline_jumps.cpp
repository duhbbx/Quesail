// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/connection_options.hpp"
#include "quesail/i18n.hpp"
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void failInlineJump(const QString &message) {
    throw std::runtime_error(message.toUtf8().constData());
}

} // namespace

QJsonArray sshInlineJumpsToJson(const QVector<SshInlineJumpHop> &hops) {
    QJsonArray out;
    for (const auto &hop : hops) {
        if (!isSshInlineJumpId(hop.id))
            continue;
        // Password and passphrase are session-only and MUST NEVER be persisted.
        out.append(QJsonObject{
            {QStringLiteral("id"), hop.id},
            {QStringLiteral("name"), hop.name},
            {QStringLiteral("host"), hop.host},
            {QStringLiteral("port"), hop.port},
            {QStringLiteral("user"), hop.user},
            {QStringLiteral("authentication"), int(hop.authentication)},
            {QStringLiteral("keyFile"), hop.keyFile},
            {QStringLiteral("knownHostsFile"), hop.knownHostsFile},
            {QStringLiteral("hostKey"), hop.hostKey},
            {QStringLiteral("passwordSecretUri"), hop.passwordSecretUri},
            {QStringLiteral("passphraseSecretUri"), hop.passphraseSecretUri}});
    }
    return out;
}

QVector<SshInlineJumpHop> readSshInlineJumps(const QJsonArray &array) {
    QVector<SshInlineJumpHop> out;
    QSet<QString> seen;
    for (const auto &entry : array) {
        if (out.size() >= maxSshJumpHosts)
            break;
        if (!entry.isObject())
            continue;
        const QJsonObject obj = entry.toObject();
        const QString id = obj.value(QStringLiteral("id")).toString();
        if (!isSshInlineJumpId(id) || seen.contains(id))
            continue;
        SshInlineJumpHop hop;
        hop.id = id;
        hop.name = obj.value(QStringLiteral("name")).toString();
        hop.host = obj.value(QStringLiteral("host")).toString().trimmed();
        hop.port = qBound(1, obj.value(QStringLiteral("port")).toInt(22), 65535);
        hop.user = obj.value(QStringLiteral("user")).toString().trimmed();
        hop.authentication =
            SshAuthentication(qBound(0, obj.value(QStringLiteral("authentication")).toInt(0), 3));
        hop.keyFile = obj.value(QStringLiteral("keyFile")).toString();
        hop.knownHostsFile = obj.value(QStringLiteral("knownHostsFile")).toString();
        hop.hostKey = obj.value(QStringLiteral("hostKey")).toString();
        hop.passwordSecretUri = obj.value(QStringLiteral("passwordSecretUri")).toString();
        hop.passphraseSecretUri = obj.value(QStringLiteral("passphraseSecretUri")).toString();
        seen.insert(id);
        out.push_back(std::move(hop));
    }
    return out;
}

void validateSshInlineJumps(const SshConnectionOptions &ssh, const QString &profileId) {
    if (ssh.jumpIds.size() > maxSshJumpHosts)
        failInlineJump(trText(QStringLiteral("SSH 最多允许 8 个跳板")));
    QSet<QString> visited;
    for (const auto &id : ssh.jumpIds) {
        if (id.isEmpty() || id == profileId || visited.contains(id))
            failInlineJump(trText(QStringLiteral("SSH 跳板链路包含重复连接")));
        visited.insert(id);
    }

    QHash<QString, const SshInlineJumpHop *> inlineMap;
    for (const auto &hop : ssh.inlineJumps) {
        if (!isSshInlineJumpId(hop.id))
            failInlineJump(trText(QStringLiteral("临时跳板标识无效")));
        if (inlineMap.contains(hop.id))
            failInlineJump(trText(QStringLiteral("SSH 跳板链路包含重复连接")));
        if (hop.host.trimmed().isEmpty() || hop.user.trimmed().isEmpty() ||
            hop.host.contains(QChar(0)) || hop.user.contains(QChar(0))) {
            failInlineJump(trText(QStringLiteral("请填写临时跳板的有效主机和用户名")));
        }
        if (hop.port < 1 || hop.port > 65535)
            failInlineJump(trText(QStringLiteral("临时跳板端口无效")));
        if (hop.authentication == SshAuthentication::PublicKey ||
            hop.authentication == SshAuthentication::PasswordAndKey) {
            const QFileInfo key(expandLocalPath(hop.keyFile));
            if (hop.keyFile.trimmed().isEmpty() || !key.isFile() || !key.isReadable())
                failInlineJump(trText(QStringLiteral("请选择可读取的临时跳板 SSH 私钥文件")));
        }
        inlineMap.insert(hop.id, &hop);
    }

    for (const auto &id : ssh.jumpIds) {
        if (isSshInlineJumpId(id) && !inlineMap.contains(id))
            failInlineJump(trText(QStringLiteral("临时跳板配置已移除，请重新编辑跳板链路")));
    }
}

} // namespace quesail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_copy_menu.hpp"
#include "components.hpp"
#include "quesail/connection_uri_format.hpp"
#include "quesail/i18n.hpp"
#include "quesail/secret_store.hpp"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QMenu>

namespace quesail::ui {

QMenu *appendConnectionCopyMenu(QMenu &menu,
                                const quesail::ConnectionProfile &profile,
                                const QString &storePath,
                                QObject *context,
                                std::function<void(const QString &)> notifyStatus) {
    auto *sub = addIconMenu(menu, QuickActionIcon::ConnectionLink,
                            quesail::trText(QStringLiteral("复制连接信息")));
    sub->setObjectName(QStringLiteral("contextCopyConnectionInfo"));

    const auto addCopyItem = [&](quesail::ConnectionCopyKind kind,
                                 const char *objectName,
                                 const QString &label,
                                 const QString &statusCopied) {
        const auto preview = quesail::formatConnectionCopyText(profile, kind);
        auto *action = addIconAction(
            *sub, QuickActionIcon::ConnectionLink, label, context,
            [profile, storePath, kind, statusCopied, notifyStatus] {
                auto snapshot = profile;
                snapshot.credentialStorePath = storePath;
                const bool needsSecret =
                    kind == quesail::ConnectionCopyKind::ConnectionUrlWithPassword ||
                    kind == quesail::ConnectionCopyKind::JdbcUrlWithCredentials ||
                    kind == quesail::ConnectionCopyKind::PasswordPlaintext;
                if (needsSecret && snapshot.password.isEmpty() &&
                    quesail::hasRememberedSecrets(snapshot) && !snapshot.secretsLoaded) {
                    try {
                        quesail::loadConnectionSecrets(snapshot);
                    } catch (const std::exception &error) {
                        if (notifyStatus)
                            notifyStatus(QString::fromUtf8(error.what()));
                        return;
                    }
                }
                const auto result = quesail::formatConnectionCopyText(snapshot, kind);
                if (kind == quesail::ConnectionCopyKind::PasswordPlaintext && result.text.isEmpty()) {
                    if (notifyStatus)
                        notifyStatus(quesail::trText(QStringLiteral("该连接未保存密码")));
                    return;
                }
                if (result.text.isEmpty())
                    return;
                QApplication::clipboard()->setText(result.text);
                if (notifyStatus)
                    notifyStatus(statusCopied);
            });
        action->setObjectName(QString::fromLatin1(objectName));
        action->setEnabled(preview.available);
    };

    addCopyItem(quesail::ConnectionCopyKind::ConnectionUrl,
                "contextCopyConnectionUrl",
                quesail::trText(QStringLiteral("连接 URL")),
                quesail::trText(QStringLiteral("已复制连接 URL")));
    addCopyItem(quesail::ConnectionCopyKind::ConnectionUrlWithPassword,
                "contextCopyConnectionUrlWithPassword",
                quesail::trText(QStringLiteral("连接 URL（含密码）")),
                quesail::trText(QStringLiteral("已复制连接 URL（含密码）")));
    addCopyItem(quesail::ConnectionCopyKind::JdbcUrl,
                "contextCopyJdbcUrl",
                quesail::trText(QStringLiteral("JDBC URL")),
                quesail::trText(QStringLiteral("已复制 JDBC URL")));
    addCopyItem(quesail::ConnectionCopyKind::JdbcUrlWithCredentials,
                "contextCopyJdbcUrlWithCredentials",
                quesail::trText(QStringLiteral("JDBC URL（含账号密码）")),
                quesail::trText(QStringLiteral("已复制 JDBC URL（含账号密码）")));
    addCopyItem(quesail::ConnectionCopyKind::HostPort,
                "contextCopyHostPort",
                quesail::trText(QStringLiteral("主机:端口")),
                quesail::trText(QStringLiteral("已复制主机:端口")));
    addCopyItem(quesail::ConnectionCopyKind::PasswordPlaintext,
                "contextCopyPasswordPlaintext",
                quesail::trText(QStringLiteral("密码（原文）")),
                quesail::trText(QStringLiteral("已复制密码")));
    return sub;
}

} // namespace quesail::ui

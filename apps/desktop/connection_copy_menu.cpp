// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_copy_menu.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/secret_store.hpp"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QMenu>
#include <QPushButton>
#include <QWidget>

namespace quesail::ui {
namespace {

bool confirmPasswordCopy(QObject *context, const std::function<bool()> &overrideConfirm) {
    if (overrideConfirm)
        return overrideConfirm();
    auto *parentWidget = qobject_cast<QWidget *>(context);
    MessageDialog dialog(
        QMessageBox::Warning,
        quesail::trText(QStringLiteral("复制含密码的连接信息")),
        quesail::trText(QStringLiteral("复制的内容将包含明文密码，任何能读取剪贴板的程序或用户都可以看到。是否继续？")),
        QMessageBox::NoButton,
        parentWidget);
    auto *cancelBtn = dialog.addButton(quesail::trText(QStringLiteral("取消")), QMessageBox::RejectRole);
    auto *confirmBtn = dialog.addButton(quesail::trText(QStringLiteral("继续复制")), QMessageBox::DestructiveRole);
    confirmBtn->setProperty("messageDiscard", true);
    dialog.setDefaultButton(cancelBtn);
    dialog.exec();
    return dialog.clickedButton() == confirmBtn;
}

} // namespace

QMenu *appendConnectionCopyMenu(QMenu &menu,
                                const quesail::ConnectionProfile &profile,
                                const QString &storePath,
                                QObject *context,
                                std::function<void(const QString &)> notifyStatus,
                                const quesail::ConnectionCopyScope &scope,
                                std::function<bool()> confirmSecretCopy) {
    auto *sub = addIconMenu(menu, QuickActionIcon::ConnectionLink,
                            quesail::trText(QStringLiteral("复制连接信息")));
    sub->setObjectName(QStringLiteral("contextCopyConnectionInfo"));

    const auto addCopyItem = [&](quesail::ConnectionCopyKind kind,
                                 const char *objectName,
                                 const QString &label,
                                 const QString &statusCopied) {
        const auto preview = quesail::formatConnectionCopyText(profile, kind, scope);
        auto *action = addIconAction(
            *sub, QuickActionIcon::ConnectionLink, label, context,
            [profile, storePath, kind, scope, statusCopied, notifyStatus, context, confirmSecretCopy] {
                const bool needsSecret =
                    kind == quesail::ConnectionCopyKind::ConnectionUrlWithPassword ||
                    kind == quesail::ConnectionCopyKind::JdbcUrlWithCredentials ||
                    kind == quesail::ConnectionCopyKind::PasswordPlaintext;
                const bool willIncludePassword =
                    needsSecret &&
                    (!profile.password.isEmpty() ||
                     (profile.credentialSource != quesail::CredentialSource::Passwordless &&
                      quesail::hasRememberedSecrets(profile)));
                if (willIncludePassword && !confirmPasswordCopy(context, confirmSecretCopy))
                    return;

                auto snapshot = profile;
                snapshot.credentialStorePath = storePath;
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
                const auto result = quesail::formatConnectionCopyText(snapshot, kind, scope);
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

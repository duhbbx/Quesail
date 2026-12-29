// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "remote_desktop_pane.hpp"
#include "components.hpp"
#include "../src/core/remote_desktop_tools.hpp"
#include "quesail/i18n.hpp"

#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QThreadPool>
#include <QVBoxLayout>

namespace quesail::ui {

RemoteDesktopPane::RemoteDesktopPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent), profile_(profile) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *bar = new QHBoxLayout;
    auto *probeBtn = new PushButton(quesail::trText(QStringLiteral("探测连通性")));
    auto *exportBtn = new PushButton(quesail::trText(QStringLiteral("导出 RDP 会话文件")));
    exportBtn->setEnabled(profile.driver == quesail::DatabaseKind::Rdp);
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    statusLabel_->setProperty("i18nSkip", true);
    bar->addWidget(probeBtn);
    bar->addWidget(exportBtn);
    bar->addStretch();
    bar->addWidget(statusLabel_);
    root->addLayout(bar);

    previewEdit_ = new QPlainTextEdit;
    previewEdit_->setReadOnly(true);
    previewEdit_->setProperty("i18nSkip", true);
    quesail::RemoteDesktopSession sess;
    sess.host = profile.host;
    sess.port = profile.port > 0 ? profile.port : (profile.driver == quesail::DatabaseKind::Rdp ? 3389 : 5900);
    sess.username = profile.user;
    const bool isRdp = profile.driver == quesail::DatabaseKind::Rdp;
    previewEdit_->setPlainText(isRdp
        ? quesail::buildRdpFileContent(sess)
        : quesail::buildRemoteDesktopLaunchCommand(false, sess));
    root->addWidget(previewEdit_, 1);

    connect(probeBtn, &QPushButton::clicked, this, &RemoteDesktopPane::probe);
    connect(exportBtn, &QPushButton::clicked, this, &RemoteDesktopPane::exportRdpFile);
}

void RemoteDesktopPane::probe() {
    const bool isRdp = profile_.driver == quesail::DatabaseKind::Rdp;
    const QString host = profile_.host;
    const int port = profile_.port > 0 ? profile_.port : (isRdp ? 3389 : 5900);
    statusLabel_->setText(quesail::trText(QStringLiteral("探测中")));
    QPointer<RemoteDesktopPane> self(this);
    QThreadPool::globalInstance()->start([self, isRdp, host, port] {
        try {
            QString info, err;
            const bool ok = isRdp
                ? quesail::probeRdpServer(host, port, &info, &err)
                : quesail::probeVncServer(host, port, &info, &err);
            QMetaObject::invokeMethod(self, [self, ok, info, err] {
                if (!self) return;
                self->statusLabel_->setText(ok ? info : err);
            }, Qt::QueuedConnection);
        } catch (...) {
        }
    });
}

void RemoteDesktopPane::exportRdpFile() {
    const QString path = QFileDialog::getSaveFileName(this, quesail::trText(QStringLiteral("导出 RDP 会话文件")),
                                                      profile_.host + QStringLiteral(".rdp"),
                                                      QStringLiteral("RDP Files (*.rdp)"));
    if (path.isEmpty()) return;
    quesail::RemoteDesktopSession sess;
    sess.host = profile_.host;
    sess.port = profile_.port > 0 ? profile_.port : 3389;
    sess.username = profile_.user;
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(quesail::buildRdpFileContent(sess).toUtf8());
        statusLabel_->setText(quesail::trText(QStringLiteral("已导出（不含密码）")));
    }
}

} // namespace quesail::ui

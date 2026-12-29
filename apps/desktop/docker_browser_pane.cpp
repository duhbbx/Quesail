// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "docker_browser_pane.hpp"
#include "components.hpp"
#include "../src/core/docker_tools.hpp"
#include "quesail/i18n.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTabWidget>
#include <QTableWidget>
#include <QThreadPool>
#include <QVBoxLayout>

namespace quesail::ui {

DockerBrowserPane::DockerBrowserPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent), profile_(profile) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *bar = new QHBoxLayout;
    auto *refreshBtn = new PushButton(quesail::trText(QStringLiteral("刷新")));
    auto *startBtn = new PushButton(quesail::trText(QStringLiteral("启动")));
    auto *stopBtn = new PushButton(quesail::trText(QStringLiteral("停止")));
    auto *restartBtn = new PushButton(quesail::trText(QStringLiteral("重启")));
    auto *logsBtn = new PushButton(quesail::trText(QStringLiteral("查看日志")));
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    statusLabel_->setProperty("i18nSkip", true);
    bar->addWidget(refreshBtn);
    bar->addWidget(startBtn);
    bar->addWidget(stopBtn);
    bar->addWidget(restartBtn);
    bar->addWidget(logsBtn);
    bar->addStretch();
    bar->addWidget(statusLabel_);
    root->addLayout(bar);

    tabs_ = new QTabWidget;
    containersTable_ = new QTableWidget(0, 5);
    containersTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("容器 ID")),
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("镜像")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("Compose 项目"))
    });
    containersTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    containersTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    containersTable_->horizontalHeader()->setStretchLastSection(true);
    tabs_->addTab(containersTable_, quesail::trText(QStringLiteral("容器")));

    imagesTable_ = new QTableWidget(0, 3);
    imagesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("镜像 ID")),
        quesail::trText(QStringLiteral("标签")),
        quesail::trText(QStringLiteral("大小"))
    });
    imagesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    imagesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    imagesTable_->horizontalHeader()->setStretchLastSection(true);
    tabs_->addTab(imagesTable_, quesail::trText(QStringLiteral("镜像")));

    logsEdit_ = new QPlainTextEdit;
    logsEdit_->setReadOnly(true);
    logsEdit_->setProperty("i18nSkip", true);
    tabs_->addTab(logsEdit_, quesail::trText(QStringLiteral("日志")));
    root->addWidget(tabs_, 1);

    connect(refreshBtn, &QPushButton::clicked, this, &DockerBrowserPane::refreshAll);
    connect(startBtn, &QPushButton::clicked, this, [this] { runContainerAction(QStringLiteral("start")); });
    connect(stopBtn, &QPushButton::clicked, this, [this] { runContainerAction(QStringLiteral("stop")); });
    connect(restartBtn, &QPushButton::clicked, this, [this] { runContainerAction(QStringLiteral("restart")); });
    connect(logsBtn, &QPushButton::clicked, this, &DockerBrowserPane::loadSelectedLogs);

    refreshAll();
}

void DockerBrowserPane::refreshAll() {
    const auto ep = quesail::parseDockerEndpoint(profile_.host, profile_.port, profile_.tls);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在读取 Docker 状态")));
    QPointer<DockerBrowserPane> self(this);
    QThreadPool::globalInstance()->start([self, ep] {
        try {
            QString ver, cErr, iErr;
            const bool alive = quesail::pingDockerEngine(ep, &ver, &cErr);
            const auto containers = alive ? quesail::listDockerContainers(ep, true, &cErr) : QVector<quesail::DockerContainerInfo>{};
            const auto images = alive ? quesail::listDockerImages(ep, &iErr) : QVector<quesail::DockerImageInfo>{};
            QMetaObject::invokeMethod(self, [self, alive, ver, cErr, containers, images] {
                if (!self) return;
                self->statusLabel_->setText(alive ? ver : cErr);
                self->containersTable_->setRowCount(int(containers.size()));
                for (int r = 0; r < int(containers.size()); ++r) {
                    const auto &c = containers.at(r);
                    self->containersTable_->setItem(r, 0, new QTableWidgetItem(c.shortId));
                    self->containersTable_->setItem(r, 1, new QTableWidgetItem(c.name));
                    self->containersTable_->setItem(r, 2, new QTableWidgetItem(c.image));
                    self->containersTable_->setItem(r, 3, new QTableWidgetItem(c.status));
                    self->containersTable_->setItem(r, 4, new QTableWidgetItem(c.composeProject));
                }
                self->imagesTable_->setRowCount(int(images.size()));
                for (int r = 0; r < int(images.size()); ++r) {
                    const auto &im = images.at(r);
                    self->imagesTable_->setItem(r, 0, new QTableWidgetItem(im.id));
                    self->imagesTable_->setItem(r, 1, new QTableWidgetItem(im.tags.join(QStringLiteral(", "))));
                    self->imagesTable_->setItem(r, 2, new QTableWidgetItem(QStringLiteral("%1 MB").arg(im.sizeBytes / (1024 * 1024))));
                }
            }, Qt::QueuedConnection);
        } catch (...) {
        }
    });
}

void DockerBrowserPane::runContainerAction(const QString &action) {
    const int row = containersTable_->currentRow();
    if (row < 0) return;
    const QString id = containersTable_->item(row, 0)->text();
    const auto ep = quesail::parseDockerEndpoint(profile_.host, profile_.port, profile_.tls);
    QPointer<DockerBrowserPane> self(this);
    QThreadPool::globalInstance()->start([self, ep, id, action] {
        try {
            QString err;
            const bool ok = quesail::dockerContainerAction(ep, id, action, &err);
            QMetaObject::invokeMethod(self, [self, ok, err] {
                if (!self) return;
                if (!ok) self->statusLabel_->setText(err);
                else self->refreshAll();
            }, Qt::QueuedConnection);
        } catch (...) {
        }
    });
}

void DockerBrowserPane::loadSelectedLogs() {
    const int row = containersTable_->currentRow();
    if (row < 0) return;
    const QString id = containersTable_->item(row, 0)->text();
    const auto ep = quesail::parseDockerEndpoint(profile_.host, profile_.port, profile_.tls);
    QPointer<DockerBrowserPane> self(this);
    QThreadPool::globalInstance()->start([self, ep, id] {
        try {
            QString err;
            const auto lines = quesail::fetchDockerContainerLogs(ep, id, 200, &err);
            QString text;
            for (const auto &l : lines)
                text += (l.streamType == 2 ? QStringLiteral("[stderr] ") : QStringLiteral("[stdout] ")) + l.text + QLatin1Char('\n');
            QMetaObject::invokeMethod(self, [self, text, err] {
                if (!self) return;
                self->logsEdit_->setPlainText(err.isEmpty() ? text : err);
                self->tabs_->setCurrentWidget(self->logsEdit_);
            }, Qt::QueuedConnection);
        } catch (...) {
        }
    });
}

} // namespace quesail::ui

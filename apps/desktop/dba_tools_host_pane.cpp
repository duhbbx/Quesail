// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_tools_host_pane.hpp"

#include "chrome_buttons.hpp"
#include "dba_cluster_attach.hpp"
#include "main_window.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "workspace_tabs.hpp"

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QKeyEvent>
#include <QPushButton>
#include <QSizePolicy>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QString hostConnectionKey(const ConnectionProfile &profile) {
    if (!profile.id.trimmed().isEmpty())
        return profile.id.trimmed();
    return QStringLiteral("%1|%2|%3|%4")
        .arg(databaseKindKey(profile.driver), profile.host.trimmed())
        .arg(profile.port)
        .arg(profile.database.trimmed());
}

void hideRedundantCloseButtons(QDialog *dlg) {
    if (!dlg)
        return;
    const QString closeZh = QStringLiteral("关闭");
    const QString closeTr = trText(closeZh).trimmed();
    for (QDialogButtonBox *box : dlg->findChildren<QDialogButtonBox *>()) {
        if (auto *closeBtn = box->button(QDialogButtonBox::Close))
            closeBtn->hide();
    }
    for (QPushButton *btn : dlg->findChildren<QPushButton *>()) {
        const QString text = btn->text().trimmed();
        if (text == closeZh || (!closeTr.isEmpty() && text == closeTr))
            btn->hide();
    }
}

} // namespace

DbaToolsHostPane::DbaToolsHostPane(const ConnectionProfile &profile,
                                   const QString &toolKey,
                                   const std::function<QDialog *(QWidget *)> &factory,
                                   QWidget *parent)
    : WorkspacePane(parent),
      toolKey_(toolKey),
      connectionKey_(hostConnectionKey(profile)),
      driver_(profile.driver) {
    kind = WorkspaceTabKind::Definition;
    profileId = profile.id;
    database = profile.database;
    setObjectName(QStringLiteral("dbaToolsHostPane"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    if (QDialog *dlg = factory ? factory(this) : nullptr) {
        embedded_ = dlg;
        dlg->setWindowFlags(Qt::Widget);
        dlg->setAttribute(Qt::WA_DeleteOnClose, false);
        dlg->setSizeGripEnabled(false);
        dlg->setMinimumSize(0, 0);
        dlg->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        dlg->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        hideRedundantCloseButtons(dlg);
        layout->addWidget(dlg, 1);
        dlg->show();
        dlg->installEventFilter(this);
        connect(dlg, &QDialog::finished, this, [this](int) {
            emit closeTabRequested();
        });
    }
}

bool DbaToolsHostPane::selectPageByObjectName(const QString &pageObjectName) {
    if (!embedded_ || pageObjectName.trimmed().isEmpty())
        return false;
    return selectDbaDialogPageByObjectName(embedded_.data(), pageObjectName);
}

QJsonObject DbaToolsHostPane::sessionState() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("tool"), QStringLiteral("dbaToolsHost"));
    obj.insert(QStringLiteral("toolKey"), toolKey_);
    obj.insert(QStringLiteral("profileId"), profileId);
    return obj;
}

bool DbaToolsHostPane::eventFilter(QObject *obj, QEvent *event) {
    if (obj == embedded_.data() && event) {
        if (event->type() == QEvent::KeyPress) {
            if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape &&
                QApplication::activePopupWidget() == nullptr) {
                return true;
            }
        } else if (event->type() == QEvent::Close) {
            event->ignore();
            emit closeTabRequested();
            return true;
        }
    }
    return WorkspacePane::eventFilter(obj, event);
}

void openDbaToolsHostPane(MainWindow *window,
                          const ConnectionProfile &profile,
                          const QString &toolKey,
                          const QString &tabTitle,
                          const std::function<QDialog *(QWidget *)> &factory,
                          const QString &initialPageObjectName) {
    if (!window || !window->tabs_ || !factory)
        return;
    const QString connKey = hostConnectionKey(profile);
    for (int i = 0; i < window->tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<DbaToolsHostPane *>(window->tabs_->widget(i))) {
            if (existing->toolKey() == toolKey && existing->connectionKey() == connKey) {
                if (!initialPageObjectName.isEmpty())
                    existing->selectPageByObjectName(initialPageObjectName);
                window->tabs_->setCurrentIndex(i);
                return;
            }
        }
    }

    auto *pane = new DbaToolsHostPane(profile, toolKey, factory, window);
    if (!initialPageObjectName.isEmpty())
        pane->selectPageByObjectName(initialPageObjectName);
    QPointer<DbaToolsHostPane> guarded(pane);
    QObject::connect(pane, &DbaToolsHostPane::closeTabRequested, window, [window, guarded] {
        if (window && guarded)
            window->requestCloseWorkspaceTab(guarded);
    });

    QString resolvedTitle = tabTitle.trimmed();
    if (resolvedTitle.isEmpty()) {
        const QString engineName = databaseKindName(profile.driver);
        const QString connName = profile.name.trimmed().isEmpty()
                                     ? (profile.host.trimmed().isEmpty() ? engineName : profile.host.trimmed())
                                     : profile.name.trimmed();
        resolvedTitle = trText(QStringLiteral("%1 · DBA 工具箱")).arg(connName);
    }
    const int idx = window->addWorkspaceTab(pane, resolvedTitle, databaseIcon(profile.driver));
    window->tabs_->setCurrentIndex(idx);
}

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cn_pg_tools_dialog.hpp"
#include "cn_pg_tools_pane.hpp"

#include "quesail/cn_pg_dba.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QVBoxLayout>

namespace quesail::ui {

CnPgToolsDialog::CnPgToolsDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    const QString engineName = cnPgEngineDisplayName(profile.driver);
    setWindowTitle(trText(QStringLiteral("%1 DBA 工具箱")).arg(engineName));
    resize(1020, 700);
    setMinimumSize(860, 580);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    pane_ = new CnPgToolsPane(profile, false, this);
    layout->addWidget(pane_);
    connect(pane_, &CnPgToolsPane::closeRequested, this, &QDialog::close);

    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
}

CnPgToolsDialog::~CnPgToolsDialog() = default;

void CnPgToolsDialog::switchToPage(int index) {
    if (pane_)
        pane_->switchToPage(index);
}

int CnPgToolsDialog::currentPageIndex() const {
    return pane_ ? pane_->currentPageIndex() : -1;
}

QString CnPgToolsDialog::consoleText() const {
    return pane_ ? pane_->consoleText() : QString{};
}

QString CnPgToolsDialog::headerTitleText() const {
    return pane_ ? pane_->headerTitleText() : QString{};
}

QString CnPgToolsDialog::headerEngineBadgeText() const {
    return pane_ ? pane_->headerEngineBadgeText() : QString{};
}

void CnPgToolsDialog::previewCompatibilitySql() {
    if (pane_)
        pane_->previewCompatibilitySql();
}

void CnPgToolsDialog::previewDumpCommand() {
    if (pane_)
        pane_->previewDumpCommand();
}

void CnPgToolsDialog::previewRestoreCommand() {
    if (pane_)
        pane_->previewRestoreCommand();
}

void CnPgToolsDialog::refreshThemeStyles() {
    applyTheme(this);
    if (pane_)
        pane_->refreshThemeStyles();
}

} // namespace quesail::ui

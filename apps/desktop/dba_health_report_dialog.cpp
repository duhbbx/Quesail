// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_health_report_dialog.hpp"
#include "dba_health_report_pane.hpp"

#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QVBoxLayout>

namespace quesail::ui {

DbaHealthReportDialog::DbaHealthReportDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent) {
    setObjectName(QStringLiteral("dbaHealthDialog"));
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(trText(QStringLiteral("DBA 一键健康体检与报告")));
    resize(1020, 720);
    setMinimumSize(860, 580);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    pane_ = new DbaHealthReportPane(profile, false, this);
    layout->addWidget(pane_);
    connect(pane_, &DbaHealthReportPane::closeRequested, this, &QDialog::close);

    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
}

DbaHealthReportDialog::~DbaHealthReportDialog() = default;

void DbaHealthReportDialog::loadDemoReport() {
    if (pane_)
        pane_->loadDemoReport();
}

void DbaHealthReportDialog::switchToPage(int index) {
    if (pane_)
        pane_->switchToPage(index);
}

int DbaHealthReportDialog::currentPageIndex() const {
    return pane_ ? pane_->currentPageIndex() : -1;
}

int DbaHealthReportDialog::healthScore() const {
    return pane_ ? pane_->healthScore() : -1;
}

void DbaHealthReportDialog::refreshThemeStyles() {
    applyTheme(this);
    if (pane_)
        pane_->refreshThemeStyles();
}

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_live_monitor_dialog.hpp"
#include "dba_live_monitor_pane.hpp"

#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QVBoxLayout>

namespace quesail::ui {

DbaLiveMonitorDialog::DbaLiveMonitorDialog(const ConnectionProfile &profile, QWidget *parent)
    : Dialog(parent) {
    setObjectName(QStringLiteral("dbaMonitorDialog"));
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(trText(QStringLiteral("跨库实时性能监控")));
    resize(1060, 720);
    setMinimumSize(880, 600);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    pane_ = new DbaLiveMonitorPane(profile, false, this);
    layout->addWidget(pane_);
    connect(pane_, &DbaLiveMonitorPane::closeRequested, this, &QDialog::close);

    applyTheme(this);
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
}

DbaLiveMonitorDialog::~DbaLiveMonitorDialog() = default;

void DbaLiveMonitorDialog::injectDemoSamples(int count) {
    if (pane_)
        pane_->injectDemoSamples(count);
}

int DbaLiveMonitorDialog::sampleCount() const {
    return pane_ ? pane_->sampleCount() : 0;
}

int DbaLiveMonitorDialog::alertCount() const {
    return pane_ ? pane_->alertCount() : 0;
}

void DbaLiveMonitorDialog::refreshThemeStyles() {
    applyTheme(this);
    if (pane_)
        pane_->refreshThemeStyles();
}

} // namespace quesail::ui

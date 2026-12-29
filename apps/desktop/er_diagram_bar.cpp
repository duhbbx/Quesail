// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "er_diagram_bar.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QTabBar>

namespace quesail::ui::er {
namespace m = quesail::er;

ErDiagramBar::ErDiagramBar(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("erDiagramBar"));
    auto *row = new QHBoxLayout(this);
    ui::compactToolbarRow(row, 8, 4, 2);

    tabs_ = new QTabBar(this);
    tabs_->setObjectName(QStringLiteral("erDiagramTabs"));
    tabs_->setExpanding(false);
    tabs_->setUsesScrollButtons(true);
    tabs_->setElideMode(Qt::ElideRight);
    tabs_->setDrawBase(false);
    row->addWidget(tabs_, 1);

    newBtn_ = new ui::Button(QStringLiteral("+ 新建画布"), QStringLiteral("erNewDiagram"));
    renameBtn_ = new ui::Button(QStringLiteral("重命名"), QStringLiteral("erRenameDiagram"));
    deleteBtn_ = new ui::Button(QStringLiteral("删除"), QStringLiteral("erDeleteDiagram"));
    assignBtn_ = new ui::Button(QStringLiteral("分配表"), QStringLiteral("erAssignDiagramEntities"));

    row->addWidget(newBtn_);
    row->addWidget(renameBtn_);
    row->addWidget(deleteBtn_);
    row->addWidget(assignBtn_);

    auto *layerLabel = new QLabel(quesail::trText(QStringLiteral("层级")), this);
    layerCombo_ = new ui::Select(this);
    layerCombo_->setObjectName(QStringLiteral("erLayerSelect"));
    layerCombo_->addItem(quesail::trText(QStringLiteral("物理")), int(m::ModelLayer::Physical));
    layerCombo_->addItem(quesail::trText(QStringLiteral("逻辑")), int(m::ModelLayer::Logical));
    layerCombo_->addItem(quesail::trText(QStringLiteral("概念")), int(m::ModelLayer::Conceptual));
    row->addWidget(layerLabel);
    row->addWidget(layerCombo_);

    auto *notationLabel = new QLabel(quesail::trText(QStringLiteral("符号")), this);
    notationCombo_ = new ui::Select(this);
    notationCombo_->setObjectName(QStringLiteral("erNotationSelect"));
    notationCombo_->addItem(QStringLiteral("Crow's Foot"), int(m::NotationKind::CrowsFoot));
    notationCombo_->addItem(QStringLiteral("IDEF1X"), int(m::NotationKind::Idef1x));
    notationCombo_->addItem(QStringLiteral("UML"), int(m::NotationKind::Uml));
    row->addWidget(notationLabel);
    row->addWidget(notationCombo_);

    connect(tabs_, &QTabBar::currentChanged, this, [this](int index) {
        if (syncing_ || index < 0)
            return;
        const QString id = tabs_->tabData(index).toString();
        if (!id.isEmpty() && diagramSelected)
            diagramSelected(id);
    });
    connect(newBtn_, &QToolButton::clicked, this, [this] {
        if (newDiagramRequested)
            newDiagramRequested();
    });
    connect(renameBtn_, &QToolButton::clicked, this, [this] {
        if (renameDiagramRequested)
            renameDiagramRequested();
    });
    connect(deleteBtn_, &QToolButton::clicked, this, [this] {
        if (deleteDiagramRequested)
            deleteDiagramRequested();
    });
    connect(assignBtn_, &QToolButton::clicked, this, [this] {
        if (assignEntitiesRequested)
            assignEntitiesRequested();
    });
    connect(layerCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (syncing_ || idx < 0)
            return;
        if (layerChanged)
            layerChanged(m::ModelLayer(layerCombo_->itemData(idx).toInt()));
    });
    connect(notationCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (syncing_ || idx < 0)
            return;
        if (notationChanged)
            notationChanged(m::NotationKind(notationCombo_->itemData(idx).toInt()));
    });

    ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void ErDiagramBar::syncFromProject(const m::Project &project) {
    syncing_ = true;
    const QSignalBlocker blockTabs(tabs_);
    const QSignalBlocker blockLayer(layerCombo_);
    const QSignalBlocker blockNotation(notationCombo_);

    while (tabs_->count() > 0)
        tabs_->removeTab(0);

    int activeIdx = 0;
    for (int i = 0; i < int(project.diagrams.size()); ++i) {
        const m::DiagramCanvas &d = project.diagrams.at(i);
        const int tabIdx = tabs_->addTab(d.name);
        tabs_->setTabData(tabIdx, d.id);
        if (d.id == project.activeDiagramId)
            activeIdx = tabIdx;
    }
    if (tabs_->count() > 0)
        tabs_->setCurrentIndex(activeIdx);

    const bool multi = int(project.diagrams.size()) > 1;
    deleteBtn_->setEnabled(multi);
    renameBtn_->setEnabled(tabs_->count() > 0);
    assignBtn_->setEnabled(tabs_->count() > 0);

    const int layerIdx = layerCombo_->findData(int(project.activeLayer));
    if (layerIdx >= 0)
        layerCombo_->setCurrentIndex(layerIdx);

    const int notationIdx = notationCombo_->findData(int(project.notation));
    if (notationIdx >= 0)
        notationCombo_->setCurrentIndex(notationIdx);

    syncing_ = false;
}

void ErDiagramBar::applyTheme() {
    if (refreshingTheme_)
        return;
    refreshingTheme_ = true;
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "#erDiagramBar { background: %1; border-bottom: 1px solid %2; }"
        "#erDiagramTabs::tab { color: %3; background: transparent; padding: 3px 10px; margin-right: 2px; border-bottom: 2px solid transparent; }"
        "#erDiagramTabs::tab:selected { color: %4; border-bottom: 2px solid %5; font-weight: 600; }"
        "#erDiagramTabs::tab:hover { color: %4; }")
        .arg(c.bgPanelHeader, c.borderSubtle, c.textSecondary, c.textPrimary, c.accent));
    refreshingTheme_ = false;
}

void ErDiagramBar::updateLabels() {
    const QSignalBlocker blockLayer(layerCombo_);
    if (layerCombo_->count() >= 3) {
        layerCombo_->setItemText(0, quesail::trText(QStringLiteral("物理")));
        layerCombo_->setItemText(1, quesail::trText(QStringLiteral("逻辑")));
        layerCombo_->setItemText(2, quesail::trText(QStringLiteral("概念")));
    }
}

} // namespace quesail::ui::er

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "search_workbench_pane.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/search_index.hpp"
#include "search_dialogs.hpp"

#include <QApplication>
#include <QClipboard>
#include <QJsonDocument>
#include <QLabel>
#include <QTabWidget>
#include <QTableWidget>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;
} // namespace

void SearchWorkbenchPane::refreshIndices() {
    loadIndices();
    loadOverview();
    if (tabs_ && tabs_->currentIndex() == 2 && docsIndexSelect_ &&
        !docsIndexSelect_->currentText().trimmed().isEmpty()) {
        runDocumentSearch(0);
    }
}

void SearchWorkbenchPane::createIndex() {
    if (const auto cmd = quesail::searchui::promptCreateSearchIndex(this)) {
        enqueueTask(TaskKind::IndexMutation, *cmd, cmd->value("index").toString(), true, true);
    }
}

void SearchWorkbenchPane::editSelectedIndexSettings() {
    const auto entry = selectedIndexEntry();
    if (!entry || entry->uuid.isEmpty()) return;
    const auto current = QJsonDocument::fromJson(indexSettingsView_->toPlainText().toUtf8()).object();
    if (const auto cmd = quesail::searchui::promptEditSearchSettings(this, entry->index, entry->uuid, current)) {
        enqueueTask(TaskKind::IndexMutation, *cmd, entry->index, true, true);
    }
}

void SearchWorkbenchPane::editSelectedIndexMapping() {
    const auto entry = selectedIndexEntry();
    if (!entry || entry->uuid.isEmpty()) return;
    const auto current = QJsonDocument::fromJson(indexMappingView_->toPlainText().toUtf8()).object();
    if (const auto cmd = quesail::searchui::promptEditSearchMapping(this, entry->index, entry->uuid, current)) {
        enqueueTask(TaskKind::IndexMutation, *cmd, entry->index, true, true);
    }
}

void SearchWorkbenchPane::runIndexLifecycle(const QString &operation, const QJsonObject &extra) {
    const auto entry = selectedIndexEntry();
    if (!entry) return;
    QJsonObject cmd = extra;
    cmd["operation"] = operation;
    cmd["index"] = entry->index;
    const bool catalogMutating = quesail::isSearchCatalogChange(operation);
    enqueueTask(TaskKind::IndexLifecycle, cmd, entry->index, true, catalogMutating);
}

void SearchWorkbenchPane::clearSelectedIndex() {
    const auto entry = selectedIndexEntry();
    if (!entry || entry->uuid.isEmpty()) return;
    if (!quesail::searchui::confirmSearchTargetName(
            this,
            quesail::trText(QStringLiteral("清空索引数据 · %1")).arg(entry->index),
            quesail::trText(QStringLiteral("此操作将删除索引 %1 中的全部文档且不可恢复。请输入完整索引名称 %1 以确认清空：")).arg(entry->index),
            entry->index,
            quesail::trText(QStringLiteral("确认清空")))) {
        return;
    }
    const QJsonObject cmd{
        {"operation", QStringLiteral("clearIndex")},
        {"index", entry->index},
        {"uuid", entry->uuid},
        {"confirm", entry->index}
    };
    enqueueTask(TaskKind::IndexLifecycle, cmd, entry->index, true, true);
}

void SearchWorkbenchPane::deleteSelectedIndex() {
    const auto entry = selectedIndexEntry();
    if (!entry || entry->uuid.isEmpty()) return;
    if (!quesail::searchui::confirmSearchTargetName(
            this,
            quesail::trText(QStringLiteral("删除索引 · %1")).arg(entry->index),
            quesail::trText(QStringLiteral("删除操作不可恢复。请输入完整索引名称 %1 以确认删除：")).arg(entry->index),
            entry->index)) {
        return;
    }
    const QJsonObject cmd{
        {"operation", QStringLiteral("deleteIndex")},
        {"index", entry->index},
        {"uuid", entry->uuid},
        {"confirm", entry->index}
    };
    enqueueTask(TaskKind::IndexMutation, cmd, entry->index, true, true);
}

void SearchWorkbenchPane::runReindex() {
    QStringList names;
    for (const auto &e : indices_) if (!e.index.startsWith('.')) names << e.index;
    const auto entry = selectedIndexEntry();
    if (const auto cmd = quesail::searchui::promptSearchReindex(this, names, entry ? entry->index : QString{})) {
        enqueueTask(TaskKind::Reindex, *cmd, QStringLiteral("reindex"), true, true);
    }
}

void SearchWorkbenchPane::showIndicesContextMenu(const QPoint &pos) {
    if (const auto idx = indicesTable_->indexAt(pos); idx.isValid()) {
        indicesTable_->setCurrentCell(idx.row(), idx.column());
        indicesTable_->selectRow(idx.row());
    }
    const auto entry = selectedIndexEntry();
    const bool hasIndex = entry.has_value();
    const bool writable = hasIndex && !readOnly_ && !entry->index.startsWith(QLatin1Char('.'));
    const bool hasUuid = hasIndex && !entry->uuid.isEmpty();

    ContextMenu menu(this);
    menu.setObjectName(QStringLiteral("esIndicesContextMenu"));
    if (hasIndex) {
        const QString indexName = entry->index;
        addIconAction(menu, Icon::Search, quesail::trText(QStringLiteral("浏览文档")), this, [this, indexName] {
            openSection(QStringLiteral("documents"), indexName);
        });
        addIconAction(menu, Icon::Sequence, quesail::trText(QStringLiteral("数据生成")), this, [this, indexName] {
            emit generateDataRequested(indexName);
        });
        addIconAction(menu, Icon::Terminal, quesail::trText(QStringLiteral("在 REST 控制台搜索")), this, [this, indexName] {
            openRestRequest(QStringLiteral("POST"),
                            QLatin1Char('/') + indexName + QStringLiteral("/_search"),
                            QStringLiteral("{\n  \"query\": {\n    \"match_all\": {}\n  }\n}"));
        });
        menu.addSeparator();
        addIconAction(menu, Icon::Columns, quesail::trText(QStringLiteral("更新映射")), this, &SearchWorkbenchPane::editSelectedIndexMapping)
            ->setEnabled(writable && hasUuid);
        addIconAction(menu, Icon::Settings, quesail::trText(QStringLiteral("编辑设置")), this, &SearchWorkbenchPane::editSelectedIndexSettings)
            ->setEnabled(writable && hasUuid);
        addIconAction(menu, Icon::Run, quesail::trText(QStringLiteral("打开索引")), this, [this] {
            runIndexLifecycle(QStringLiteral("openIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Close, quesail::trText(QStringLiteral("关闭索引")), this, [this] {
            runIndexLifecycle(QStringLiteral("closeIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Refresh, quesail::trText(QStringLiteral("Refresh")), this, [this] {
            runIndexLifecycle(QStringLiteral("refreshIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Save, quesail::trText(QStringLiteral("Flush")), this, [this] {
            runIndexLifecycle(QStringLiteral("flushIndex"));
        })->setEnabled(writable);
        addIconAction(menu, Icon::Repair, quesail::trText(QStringLiteral("Forcemerge")), this, [this] {
            runIndexLifecycle(QStringLiteral("forcemergeIndex"), QJsonObject{{"maxSegments", 1}});
        })->setEnabled(writable);
        addIconAction(menu, Icon::Compare, quesail::trText(QStringLiteral("数据迁移 Reindex")), this, &SearchWorkbenchPane::runReindex)
            ->setEnabled(!readOnly_);
        menu.addSeparator();
        addIconAction(menu, Icon::Copy, quesail::trText(QStringLiteral("复制索引名")), this, [this, indexName] {
            if (auto *clip = QApplication::clipboard()) clip->setText(indexName);
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制索引名：%1")).arg(indexName));
        });
        addIconAction(menu, Icon::Erase, quesail::trText(QStringLiteral("清空数据")), this, &SearchWorkbenchPane::clearSelectedIndex)
            ->setEnabled(writable && hasUuid);
        addIconAction(menu, Icon::Remove, quesail::trText(QStringLiteral("删除索引")), this, &SearchWorkbenchPane::deleteSelectedIndex)
            ->setEnabled(writable && hasUuid);
        menu.addSeparator();
    }
    addIconAction(menu, Icon::Add, quesail::trText(QStringLiteral("新建索引")), this, &SearchWorkbenchPane::createIndex)
        ->setEnabled(!readOnly_);
    addIconAction(menu, Icon::Refresh, quesail::trText(QStringLiteral("刷新")), this, &SearchWorkbenchPane::loadIndices);
    menu.exec(indicesTable_->viewport()->mapToGlobal(pos));
}

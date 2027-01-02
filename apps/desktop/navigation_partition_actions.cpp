// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_partition_actions.hpp"
#include "chrome_buttons.hpp"
#include "partition_ops_dialog.hpp"
#include "quesail/i18n.hpp"

namespace quesail::ui {
namespace {

QuickActionIcon partitionOpIcon(quesail::PartitionOpKind op) {
    using Op = quesail::PartitionOpKind;
    switch (op) {
    case Op::Add: return QuickActionIcon::Add;
    case Op::BatchAddByTime: return QuickActionIcon::Automation;
    case Op::Split: return QuickActionIcon::LayoutBeside;
    case Op::Merge: return QuickActionIcon::Fold;
    case Op::Coalesce: return QuickActionIcon::Minus;
    case Op::Reorganize: return QuickActionIcon::Transpose;
    case Op::Attach: return QuickActionIcon::Link;
    case Op::Detach: return QuickActionIcon::Disconnect;
    case Op::Exchange: return QuickActionIcon::Compare;
    case Op::MoveTablespace: return QuickActionIcon::Database;
    case Op::Analyze: return QuickActionIcon::Search;
    case Op::Rebuild: return QuickActionIcon::Refresh;
    case Op::Optimize: return QuickActionIcon::Dashboard;
    case Op::Check: return QuickActionIcon::Check;
    case Op::Repair: return QuickActionIcon::Repair;
    case Op::RemovePartitioning: return QuickActionIcon::Disable;
    case Op::Freeze: return QuickActionIcon::Save;
    case Op::ModifyStorage: return QuickActionIcon::Folder;
    case Op::Truncate: return QuickActionIcon::Erase;
    case Op::Drop: return QuickActionIcon::Remove;
    }
    return QuickActionIcon::Settings;
}

} // namespace

void openPartitionOpsDialog(QWidget* parent,
                            const quesail::ConnectionProfile& profile,
                            const quesail::CatalogNode& node,
                            quesail::PartitionOpKind initialOp,
                            const QString& initialPartition,
                            std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
                            std::function<void()> onChanged) {
    auto* dlg = new PartitionOpsDialog(profile, node, initialOp, initialPartition, std::move(resolveProfile), parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    if (onChanged) {
        QObject::connect(dlg, &PartitionOpsDialog::partitionsChanged, dlg, [onChanged](const QString&, const quesail::CatalogNode&) {
            onChanged();
        });
    }
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

void appendPartitionContextActions(QMenu& menu,
                                   QWidget* parent,
                                   const quesail::ConnectionProfile& profile,
                                   const quesail::CatalogNode& node,
                                   bool readOnly,
                                   bool idle,
                                   std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
                                   std::function<void()> onChanged,
                                   std::function<void(const quesail::CatalogNode&, quesail::PartitionOpKind, const QString&)> openPane,
                                   std::function<void(const QString&, const QString&, const QString&)> openQuery) {
    const auto caps = quesail::partitionCapabilitiesFor(profile.driver);
    if (!caps.supportsPartitions)
        return;
    const bool isSub = (node.kind == QLatin1String("subpartition")) ||
                       node.tableProperties.value(QStringLiteral("isSubpartition")).toBool();
    const QString partName = (node.kind == QLatin1String("partition") || node.kind == QLatin1String("subpartition"))
        ? node.tableProperties.value(QStringLiteral("partitionName"), node.name).toString()
        : QString{};

    const auto addOp = [&](QuickActionIcon icon, const QString& label, quesail::PartitionOpKind op, bool mutating) {
        auto* act = addIconAction(menu, icon, label, parent, [parent, profile, node, op, partName, resolveProfile, onChanged, openPane] {
            if (openPane)
                openPane(node, op, partName);
            else
                openPartitionOpsDialog(parent, profile, node, op, partName, resolveProfile, onChanged);
        });
        act->setEnabled(idle && (!mutating || !readOnly));
        return act;
    };

    const auto* manage = addOp(QuickActionIcon::Settings, quesail::trText(QStringLiteral("管理分区")), quesail::PartitionOpKind::Add, false);
    const_cast<QAction*>(manage)->setObjectName(QStringLiteral("contextManagePartitions"));

    if (node.kind == QLatin1String("partitions") || node.kind == QLatin1String("subpartitions")) {
        if (caps.supportedOps.contains(quesail::PartitionOpKind::Add))
            addOp(QuickActionIcon::Add, quesail::trText(QStringLiteral("新增分区")), quesail::PartitionOpKind::Add, true);
        if (caps.supportedOps.contains(quesail::PartitionOpKind::BatchAddByTime))
            addOp(QuickActionIcon::Automation, quesail::trText(QStringLiteral("按时间批量生成分区")), quesail::PartitionOpKind::BatchAddByTime, true);
        if (caps.supportedOps.contains(quesail::PartitionOpKind::Repair) && caps.isOlapPartitionEngine)
            addOp(QuickActionIcon::Repair, quesail::trText(QStringLiteral("修复分区元数据")), quesail::PartitionOpKind::Repair, true);
        return;
    }

    if (node.kind == QLatin1String("partition") || node.kind == QLatin1String("subpartition")) {
        if (openQuery && !partName.isEmpty()) {
            const auto tblNode = buildPartitionPreviewTableNode(profile.driver, node);
            const QString previewSql = quesail::buildPartitionDataPreviewSql(
                profile.driver, tblNode, partName,
                node.tableProperties.value(QStringLiteral("partitionSchema"), node.schema).toString(),
                node.tableProperties.value(QStringLiteral("sqlServerPartitionFunction")).toString(),
                node.tableProperties.value(QStringLiteral("sqlServerPartitionKey")).toString(),
                node.tableProperties.value(QStringLiteral("partitionNumber")).toInt(),
                200, isSub);
            if (!previewSql.isEmpty()) {
                auto* qAct = addIconAction(menu, QuickActionIcon::Query, quesail::trText(QStringLiteral("新建分区查询")), parent,
                                           [openQuery, node, previewSql] {
                                               openQuery(node.database, node.schema, previewSql);
                                           });
                qAct->setEnabled(idle);
            }
        }
        const QList<quesail::PartitionOpKind> midOps = {
            quesail::PartitionOpKind::Split, quesail::PartitionOpKind::Merge,
            quesail::PartitionOpKind::Reorganize, quesail::PartitionOpKind::Coalesce,
            quesail::PartitionOpKind::Attach, quesail::PartitionOpKind::Detach,
            quesail::PartitionOpKind::Exchange, quesail::PartitionOpKind::Freeze,
            quesail::PartitionOpKind::ModifyStorage, quesail::PartitionOpKind::MoveTablespace,
            quesail::PartitionOpKind::Analyze, quesail::PartitionOpKind::Check,
            quesail::PartitionOpKind::Repair, quesail::PartitionOpKind::Rebuild,
            quesail::PartitionOpKind::Optimize
        };
        for (const auto op : midOps) {
            if (!caps.supportedOps.contains(op))
                continue;
            const bool mutating = (op != quesail::PartitionOpKind::Analyze && op != quesail::PartitionOpKind::Check);
            addOp(partitionOpIcon(op), quesail::partitionOpLabel(op), op, mutating);
        }
        menu.addSeparator();
        if (caps.supportedOps.contains(quesail::PartitionOpKind::Truncate))
            addOp(QuickActionIcon::Erase, quesail::trText(QStringLiteral("清空分区数据")), quesail::PartitionOpKind::Truncate, true);
        if (caps.supportedOps.contains(quesail::PartitionOpKind::Drop))
            addOp(QuickActionIcon::Remove, quesail::trText(QStringLiteral("删除分区")), quesail::PartitionOpKind::Drop, true);
        if (caps.supportedOps.contains(quesail::PartitionOpKind::RemovePartitioning))
            addOp(QuickActionIcon::Disable, quesail::trText(QStringLiteral("取消表分区")), quesail::PartitionOpKind::RemovePartitioning, true);
        return;
    }

    if (node.kind == QLatin1String("partitionFunction") || node.kind == QLatin1String("partitionScheme") ||
        node.kind == QLatin1String("partitionFunctions") || node.kind == QLatin1String("partitionSchemes")) {
        if (caps.supportedOps.contains(quesail::PartitionOpKind::Split))
            addOp(QuickActionIcon::LayoutBeside, quesail::trText(QStringLiteral("拆分分区边界")), quesail::PartitionOpKind::Split, true);
        if (caps.supportedOps.contains(quesail::PartitionOpKind::Merge))
            addOp(QuickActionIcon::Fold, quesail::trText(QStringLiteral("合并分区边界")), quesail::PartitionOpKind::Merge, true);
    }
}

bool isPartitionCatalogObjectKind(const QString& kind) {
    return kind == QLatin1String("partition") || kind == QLatin1String("subpartition") ||
           kind == QLatin1String("partitionFunction") || kind == QLatin1String("partitionScheme");
}

quesail::CatalogNode buildPartitionPreviewTableNode(quesail::DatabaseKind driver,
                                                    const quesail::CatalogNode& partitionNode) {
    quesail::CatalogNode tableNode = partitionNode;
    const QString parentTable = partitionNode.tableProperties.value(QStringLiteral("parentTable"), partitionNode.object).toString();
    const QString partName = partitionNode.tableProperties.value(QStringLiteral("partitionName"), partitionNode.name).toString();
    const QString partSchema = partitionNode.tableProperties.value(QStringLiteral("partitionSchema"), partitionNode.schema).toString();
    const bool isSub = (partitionNode.kind == QLatin1String("subpartition")) ||
                       partitionNode.tableProperties.value(QStringLiteral("isSubpartition")).toBool();
    tableNode.kind = QStringLiteral("table");
    if (quesail::partitionCapabilitiesFor(driver).usesChildTablePartitions) {
        tableNode.schema = partSchema;
        tableNode.object = tableNode.name = partName;
    } else {
        tableNode.object = tableNode.name = parentTable;
        tableNode.tableProperties.insert(QStringLiteral("activePartition"), partName);
        tableNode.tableProperties.insert(QStringLiteral("activePartitionSchema"), partSchema);
        tableNode.tableProperties.insert(QStringLiteral("activeIsSubpartition"), isSub);
        tableNode.tableProperties.insert(QStringLiteral("activePartitionDisplay"), partName);
        for (const char* key : {"sqlServerPartitionFunction", "sqlServerPartitionKey", "partitionNumber"}) {
            const QString k = QString::fromLatin1(key);
            if (partitionNode.tableProperties.contains(k))
                tableNode.tableProperties.insert(k, partitionNode.tableProperties.value(k));
        }
    }
    return tableNode;
}

} // namespace quesail::ui

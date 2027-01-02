// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_pane_partition_bar.hpp"
#include "quesail/i18n.hpp"
#include "quesail/partition_spec.hpp"

#include <QAction>
#include <QHBoxLayout>
#include <QLocale>
#include <QMenu>
#include <QRegularExpression>
#include <QSignalBlocker>

namespace quesail::ui {

void applyNodePartitionPropsToRequest(const quesail::CatalogNode& node,
                                      quesail::DataPageRequest& req) {
    if (!node.tableProperties.contains(QStringLiteral("activePartition")))
        return;
    req.partitionName = node.tableProperties.value(QStringLiteral("activePartition")).toString();
    req.partitionSchema = node.tableProperties.value(QStringLiteral("activePartitionSchema")).toString();
    req.isSubpartition = node.tableProperties.value(QStringLiteral("activeIsSubpartition")).toBool();
    req.sqlServerPartitionFunction = node.tableProperties.value(QStringLiteral("sqlServerPartitionFunction")).toString();
    req.sqlServerPartitionKey = node.tableProperties.value(QStringLiteral("sqlServerPartitionKey")).toString();
    req.partitionNumber = node.tableProperties.value(QStringLiteral("partitionNumber")).toInt();
    const QStringList multi = node.tableProperties.value(QStringLiteral("activePartitions")).toStringList();
    if (!multi.isEmpty())
        req.partitionNames = multi;
}

QString formatPartitionTabTitleSuffix(const quesail::DataPageRequest& req) {
    if (int(req.partitionNames.size()) > 1)
        return QStringLiteral(" [%1]").arg(req.partitionNames.join(QStringLiteral(", ")));
    if (!req.partitionName.trimmed().isEmpty())
        return QStringLiteral(" [%1]").arg(req.partitionName.trimmed());
    return {};
}

QString buildPartitionAwarePreviewSql(quesail::DatabaseKind driver,
                                      const quesail::CatalogNode& tableNode,
                                      const quesail::DataPageRequest& req,
                                      const QString& baseSelectSql) {
    if (req.partitionName.trimmed().isEmpty() && req.partitionNames.isEmpty())
        return baseSelectSql;
    ConnectionProfile tmp;
    tmp.driver = driver;
    QString fromClause;
    QStringList predicates;
    applyPartitionScopeToDataPage(
        tmp, tableNode, req.partitionName, req.partitionSchema,
        req.sqlServerPartitionFunction, req.sqlServerPartitionKey,
        req.partitionNumber, fromClause, predicates,
        req.isSubpartition, req.partitionNames);
    QString sql = baseSelectSql;
    if (!fromClause.trimmed().isEmpty()) {
        if (fromClause.trimmed().startsWith(QStringLiteral("FROM "), Qt::CaseInsensitive)) {
            static const QRegularExpression fromRe(
                QStringLiteral(R"(\bFROM\s+(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z0-9_]+)(?:\.(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z0-9_]+))*)"),
                QRegularExpression::CaseInsensitiveOption);
            const auto m = fromRe.match(sql);
            if (m.hasMatch())
                sql.replace(m.capturedStart(0), m.capturedLength(0), fromClause.trimmed());
        } else {
            static const QRegularExpression fromTailRe(
                QStringLiteral(R"((\bFROM\s+(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z0-9_]+)(?:\.(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z0-9_]+))*))"),
                QRegularExpression::CaseInsensitiveOption);
            const auto m = fromTailRe.match(sql);
            if (m.hasMatch())
                sql.insert(m.capturedEnd(1), fromClause);
        }
    }
    if (!predicates.isEmpty()) {
        const QString extra = predicates.join(QStringLiteral(" AND "));
        const int wherePos = sql.indexOf(QStringLiteral(" WHERE "), 0, Qt::CaseInsensitive);
        if (wherePos >= 0) {
            sql.insert(wherePos + 7, QStringLiteral("(%1) AND ").arg(extra));
        } else {
            const int orderPos = sql.indexOf(QStringLiteral(" ORDER BY "), 0, Qt::CaseInsensitive);
            const int limitPos = sql.indexOf(QStringLiteral(" LIMIT "), 0, Qt::CaseInsensitive);
            const int fetchPos = sql.indexOf(QStringLiteral(" FETCH FIRST "), 0, Qt::CaseInsensitive);
            int ins = int(sql.size());
            if (orderPos >= 0) ins = qMin(ins, orderPos);
            if (limitPos >= 0) ins = qMin(ins, limitPos);
            if (fetchPos >= 0) ins = qMin(ins, fetchPos);
            sql.insert(ins, QStringLiteral(" WHERE %1").arg(extra));
        }
    }
    return sql;
}

DataPanePartitionBar::DataPanePartitionBar(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("dataPanePartitionBar"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    label_ = new QLabel(quesail::trText(QStringLiteral("分区")), this);
    select_ = new Select(this);
    select_->setObjectName(QStringLiteral("dataPanePartitionSelect"));
    select_->setMinimumWidth(160);
    select_->setSearchMode(Select::SearchMode::Auto);
    connect(select_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (!updating_) {
            selectedMulti_.clear();
            updateMultiButtonText();
            emit partitionSelected(currentPartitionName());
        }
    });

    multiBtn_ = new PushButton(quesail::trText(QStringLiteral("多分区")), this);
    multiBtn_->setObjectName(QStringLiteral("dataPaneMultiPartitionBtn"));
    multiBtn_->setVisible(false);

    manageBtn_ = new PushButton(quesail::trText(QStringLiteral("管理分区")), this);
    manageBtn_->setObjectName(QStringLiteral("dataPaneManagePartitionsBtn"));
    manageBtn_->setIcon(quickActionIcon(QuickActionIcon::Settings));
    connect(manageBtn_, &QPushButton::clicked, this, &DataPanePartitionBar::managePartitionsRequested);

    layout->addWidget(label_);
    layout->addWidget(select_);
    layout->addWidget(multiBtn_);
    layout->addWidget(manageBtn_);
    setVisible(false);
}

void DataPanePartitionBar::setDatabaseKind(quesail::DatabaseKind driver) {
    driver_ = driver;
}

void DataPanePartitionBar::updateFromSchema(const quesail::TableDefinition& schema,
                                            const QString& activePartition,
                                            const QStringList& activePartitions) {
    spec_ = schema.partitionSpec;
    if (!spec_.enabled && !schema.partitions.isEmpty()) {
        spec_.enabled = true;
        for (const auto& p : schema.partitions) {
            quesail::TablePartitionItem item;
            item.name = item.originalName = p.name;
            item.schema = schema.node.schema;
            item.rawBoundExpr = p.highValue;
            item.ordinalPosition = p.position;
            item.estimatedRows = p.numRows;
            spec_.partitions.append(item);
        }
    }
    activeIsSub_ = schema.node.tableProperties.value(QStringLiteral("activeIsSubpartition")).toBool();
    const bool hasParts = spec_.enabled || !activePartition.isEmpty() || !activePartitions.isEmpty();
    setVisible(hasParts);
    if (!hasParts)
        return;

    const QString prev = activePartition.isEmpty() ? currentPartitionName() : activePartition;
    if (!activePartitions.isEmpty())
        selectedMulti_ = activePartitions;
    updating_ = true;
    const QSignalBlocker blocker(select_);
    select_->clear();
    select_->addItem(quesail::trText(QStringLiteral("全部分区")), QString{});
    int targetIdx = 0;
    const QLocale loc;
    for (int i = 0; i < int(spec_.partitions.size()); ++i) {
        const auto& p = spec_.partitions.at(i);
        QString label = p.name;
        QStringList meta;
        const QString bound = quesail::formatPartitionBoundDisplay(p);
        if (!bound.isEmpty())
            meta.push_back(bound);
        if (p.estimatedRows >= 0)
            meta.push_back(quesail::trText(QStringLiteral("%1 行")).arg(loc.toString(p.estimatedRows)));
        if (!meta.isEmpty())
            label = QStringLiteral("%1 (%2)").arg(p.name, meta.join(QStringLiteral(" · ")));
        select_->addItem(label, p.name);
        if (p.name == prev)
            targetIdx = i + 1;
    }
    if (!prev.isEmpty() && targetIdx == 0) {
        select_->addItem(prev, prev);
        targetIdx = select_->count() - 1;
    }
    select_->setCurrentIndex(targetIdx);
    updating_ = false;

    const bool multiCap = quesail::partitionCapabilitiesFor(driver_).supportsMultiPartitionQuery &&
                          int(spec_.partitions.size()) > 1;
    multiBtn_->setVisible(multiCap);
    if (multiCap) {
        rebuildMultiMenu();
        updateMultiButtonText();
    }
}

void DataPanePartitionBar::rebuildMultiMenu() {
    auto* menu = multiBtn_->menu();
    if (!menu) {
        menu = new QMenu(multiBtn_);
        multiBtn_->setMenu(menu);
    }
    menu->clear();
    const QSet<QString> checked(selectedMulti_.cbegin(), selectedMulti_.cend());
    for (const auto& p : spec_.partitions) {
        QAction* act = menu->addAction(p.name);
        act->setCheckable(true);
        act->setChecked(checked.contains(p.name));
        connect(act, &QAction::toggled, this, [this, name = p.name](bool on) {
            if (on) {
                if (!selectedMulti_.contains(name))
                    selectedMulti_.push_back(name);
            } else {
                selectedMulti_.removeAll(name);
            }
            updateMultiButtonText();
            emit partitionSelected(selectedMulti_.isEmpty() ? QString{} : selectedMulti_.first());
        });
    }
}

void DataPanePartitionBar::updateMultiButtonText() {
    if (!multiBtn_)
        return;
    multiBtn_->setText(selectedMulti_.isEmpty()
        ? quesail::trText(QStringLiteral("多分区"))
        : quesail::trText(QStringLiteral("多分区 (%1)")).arg(int(selectedMulti_.size())));
}

void DataPanePartitionBar::applyToRequest(quesail::DataPageRequest& req) const {
    if (int(selectedMulti_.size()) > 1) {
        req.partitionNames = selectedMulti_;
        req.partitionName = selectedMulti_.first();
    } else if (int(selectedMulti_.size()) == 1) {
        req.partitionNames = selectedMulti_;
        req.partitionName = selectedMulti_.first();
    } else {
        req.partitionNames.clear();
        req.partitionName = currentPartitionName();
    }
    req.isSubpartition = activeIsSub_;
    req.partitionSchema.clear();
    req.sqlServerPartitionFunction = spec_.sqlServerFunctionName;
    req.sqlServerPartitionKey = spec_.keyColumns.isEmpty() ? QString{} : spec_.keyColumns.first();
    req.partitionNumber = 0;
    if (req.partitionName.isEmpty())
        return;
    for (const auto& p : spec_.partitions) {
        if (p.name == req.partitionName) {
            req.partitionSchema = p.schema;
            req.partitionNumber = p.ordinalPosition;
            break;
        }
    }
}

QString DataPanePartitionBar::currentPartitionName() const {
    return select_ ? select_->currentData().toString() : QString{};
}

QStringList DataPanePartitionBar::currentPartitionNames() const {
    if (!selectedMulti_.isEmpty())
        return selectedMulti_;
    const QString single = currentPartitionName();
    return single.isEmpty() ? QStringList{} : QStringList{single};
}

void DataPanePartitionBar::setBusy(bool busy) {
    if (select_)
        select_->setEnabled(!busy);
    if (multiBtn_)
        multiBtn_->setEnabled(!busy);
    if (manageBtn_)
        manageBtn_->setEnabled(!busy);
}

} // namespace quesail::ui

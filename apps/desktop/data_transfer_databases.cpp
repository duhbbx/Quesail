// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_transfer_internal.hpp"
#include "tool_pane_project_scope.hpp"

#include "catalog_node_context.hpp"
#include "catalog_surface_spec.hpp"
#include "scope_catalog_service.hpp"

using namespace quesail::desktop::data_transfer_detail;

QFrame *DataTransferPane::buildTransferEndpointCard(QWidget *parent) {
    auto *endpointCard = new QFrame(parent);
    endpointCard->setObjectName(QStringLiteral("transferEndpointCard"));
    quesail::ui::styleCardPanel(endpointCard);
    auto *cardLayout = new QVBoxLayout(endpointCard);
    cardLayout->setContentsMargins(12, 10, 12, 10);
    cardLayout->setSpacing(8);

    auto *srcConnLbl = new QLabel(QStringLiteral("源连接"), endpointCard);
    srcConnLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    sourceConnSelect_ = new quesail::ui::Select(endpointCard);
    sourceConnSelect_->setObjectName(QStringLiteral("transferSourceConnection"));
    configureFixedElidedSelect(sourceConnSelect_, 200);
    sourceConnSelect_->enableTextFilter();
    sourceConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    sourceDbLabel_ = new QLabel(QStringLiteral("源数据库"), endpointCard);
    sourceDbSelect_ = new quesail::ui::ContextSelect(endpointCard);
    sourceDbSelect_->setObjectName(QStringLiteral("transferSourceDatabaseSelect"));
    sourceDbSelect_->setEditable(false);
    sourceDbSelect_->setSearchPlaceholder(QStringLiteral("搜索数据库"));
    configureFixedElidedSelect(sourceDbSelect_, 160);

    sourceSchemaLabel_ = new QLabel(QStringLiteral("源 Schema"), endpointCard);
    sourceSchemaLabel_->setObjectName(QStringLiteral("transferSourceSchemaLabel"));
    sourceSchemaSelect_ = new quesail::ui::ContextSelect(endpointCard);
    sourceSchemaSelect_->setObjectName(QStringLiteral("transferSourceSchemaSelect"));
    sourceSchemaSelect_->setEditable(false);
    sourceSchemaSelect_->setSearchPlaceholder(QStringLiteral("搜索 Schema"));
    configureFixedElidedSelect(sourceSchemaSelect_, 190);

    multiSchemaButton_ = new quesail::ui::Button(QStringLiteral("多 Schema (0)"),
                                                 QStringLiteral("transferMultiSchemaBtn"),
                                                 endpointCard);
    multiSchemaMenu_ = quesail::ui::attachToolbarMenu(multiSchemaButton_, Qt::AlignLeft);
    connect(multiSchemaMenu_, &QMenu::aboutToShow, this, [this] {
        if (discoveredSourceSchemas_.isEmpty())
            rebuildMultiSchemaMenu();
    });

    swapButton_ = new quesail::ui::Button(QStringLiteral("交换"),
                                          QStringLiteral("swapTransferEndpoints"),
                                          quesail::ui::QuickActionIcon::Compare,
                                          endpointCard);

    crossProjectCheck_ = createCrossProjectToggle(endpointCard, [this] { populateConnections(); });
    crossProjectCheck_->setObjectName(QStringLiteral("transferCrossProjectCheck"));

    auto *dstConnLbl = new QLabel(QStringLiteral("目标连接"), endpointCard);
    dstConnLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    targetConnSelect_ = new quesail::ui::Select(endpointCard);
    targetConnSelect_->setObjectName(QStringLiteral("transferTargetConnection"));
    configureFixedElidedSelect(targetConnSelect_, 200);
    targetConnSelect_->enableTextFilter();
    targetConnSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    targetDbLabel_ = new QLabel(QStringLiteral("目标数据库"), endpointCard);
    targetDbSelect_ = new quesail::ui::ContextSelect(endpointCard);
    targetDbSelect_->setObjectName(QStringLiteral("transferTargetDatabaseSelect"));
    targetDbSelect_->setEditable(false);
    targetDbSelect_->setSearchPlaceholder(QStringLiteral("搜索数据库"));
    configureFixedElidedSelect(targetDbSelect_, 160);

    targetSchemaLabel_ = new QLabel(QStringLiteral("目标 Schema"), endpointCard);
    targetSchemaLabel_->setObjectName(QStringLiteral("transferTargetSchemaLabel"));
    targetSchemaSelect_ = new quesail::ui::ContextSelect(endpointCard);
    targetSchemaSelect_->setObjectName(QStringLiteral("transferTargetSchemaSelect"));
    targetSchemaSelect_->setEditable(false);
    targetSchemaSelect_->setSearchPlaceholder(QStringLiteral("搜索 Schema"));
    configureFixedElidedSelect(targetSchemaSelect_, 190);

    newTargetSchemaButton_ = new quesail::ui::Button(QStringLiteral("新建目标 Schema"),
                                                     QStringLiteral("transferNewTargetSchema"),
                                                     quesail::ui::QuickActionIcon::Add,
                                                     endpointCard);

    targetStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未选择"), QStringLiteral("neutral"), endpointCard);
    targetStatusBadge_->setObjectName(QStringLiteral("transferTargetStatusBadge"));

    const int connLblW = qMax(srcConnLbl->sizeHint().width(), dstConnLbl->sizeHint().width());
    srcConnLbl->setMinimumWidth(connLblW);
    dstConnLbl->setMinimumWidth(connLblW);

    auto *srcRow = new QHBoxLayout;
    srcRow->setContentsMargins(0, 0, 0, 0);
    srcRow->setSpacing(8);
    srcRow->addWidget(srcConnLbl);
    srcRow->addWidget(sourceConnSelect_);
    srcRow->addWidget(sourceDbLabel_);
    srcRow->addWidget(sourceDbSelect_);
    srcRow->addWidget(sourceSchemaLabel_);
    srcRow->addWidget(sourceSchemaSelect_);
    srcRow->addWidget(multiSchemaButton_);
    srcRow->addStretch(1);
    cardLayout->addLayout(srcRow);

    auto *dstRow = new QHBoxLayout;
    dstRow->setContentsMargins(0, 0, 0, 0);
    dstRow->setSpacing(8);
    dstRow->addWidget(dstConnLbl);
    dstRow->addWidget(targetConnSelect_);
    dstRow->addWidget(targetDbLabel_);
    dstRow->addWidget(targetDbSelect_);
    dstRow->addWidget(targetSchemaLabel_);
    dstRow->addWidget(targetSchemaSelect_);
    dstRow->addWidget(newTargetSchemaButton_);
    dstRow->addWidget(targetStatusBadge_);
    dstRow->addWidget(swapButton_);
    dstRow->addWidget(crossProjectCheck_);
    dstRow->addStretch(1);
    cardLayout->addLayout(dstRow);

    sourceDbLabel_->setVisible(false);
    sourceDbSelect_->setVisible(false);
    targetDbLabel_->setVisible(false);
    targetDbSelect_->setVisible(false);

    connect(sourceDbSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onDatabaseChanged(Side::Source);
    });
    connect(targetDbSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onDatabaseChanged(Side::Target);
    });
    return endpointCard;
}

bool DataTransferPane::sideUsesDatabaseSelector(Side side) const {
    const auto profileOpt = findProfile(currentProfileId(side));
    if (!profileOpt)
        return false;
    const auto spec = quesail::scopeNamespaceSpec(*profileOpt);
    return spec.hasDatabase && spec.hasSchema;
}

QString DataTransferPane::selectedDatabase(Side side) const {
    if (!sideUsesDatabaseSelector(side))
        return {};
    auto *combo = (side == Side::Source) ? sourceDbSelect_ : targetDbSelect_;
    if (combo) {
        const QString data = combo->currentData().toString().trimmed();
        if (!data.isEmpty())
            return data;
        const QString text = combo->currentText().trimmed();
        if (!text.isEmpty())
            return text;
    }
    const auto profileOpt = findProfile(currentProfileId(side));
    return profileOpt ? profileOpt->database.trimmed() : QString{};
}

quesail::ConnectionProfile DataTransferPane::applySelectedDatabase(const quesail::ConnectionProfile &profile,
                                                                   Side side) const {
    quesail::ConnectionProfile scoped = profile;
    if (sideUsesDatabaseSelector(side)) {
        const QString db = selectedDatabase(side);
        if (!db.isEmpty())
            scoped.database = db;
    }
    return scoped;
}

std::optional<quesail::ConnectionProfile> DataTransferPane::authenticateEndpointProfile(Side side) {
    const auto auth = authenticateProfile(currentProfileId(side));
    if (!auth)
        return std::nullopt;
    return applySelectedDatabase(*auth, side);
}

void DataTransferPane::syncEndpointDatabaseControls(Side side, const QString &preferredDatabase) {
    const auto profileOpt = findProfile(currentProfileId(side));
    QLabel *dbLabel = (side == Side::Source) ? sourceDbLabel_ : targetDbLabel_;
    quesail::ui::ContextSelect *dbSelect = (side == Side::Source) ? sourceDbSelect_ : targetDbSelect_;
    QLabel *schemaLabel = (side == Side::Source) ? sourceSchemaLabel_ : targetSchemaLabel_;
    QStringList &cachedDbs = (side == Side::Source) ? discoveredSourceDatabases_ : discoveredTargetDatabases_;
    if (!dbLabel || !dbSelect || !schemaLabel)
        return;

    const quesail::ScopeNamespaceSpec spec = profileOpt
        ? quesail::scopeNamespaceSpec(*profileOpt)
        : quesail::ScopeNamespaceSpec{};
    const bool twoLevel = profileOpt.has_value() && spec.hasDatabase && spec.hasSchema;
    const bool dbOnly = profileOpt.has_value() && spec.hasDatabase && !spec.hasSchema;

    if (spec.databaseLabel == QLatin1String("Catalog")) {
        dbLabel->setText(QStringLiteral("Catalog"));
    } else {
        dbLabel->setText(side == Side::Source
                             ? QStringLiteral("源数据库")
                             : QStringLiteral("目标数据库"));
    }
    if (dbOnly) {
        schemaLabel->setText(side == Side::Source
                                 ? QStringLiteral("源数据库")
                                 : QStringLiteral("目标数据库"));
    } else {
        schemaLabel->setText(side == Side::Source
                                 ? QStringLiteral("源 Schema")
                                 : QStringLiteral("目标 Schema"));
    }

    dbLabel->setVisible(twoLevel);
    dbSelect->setVisible(twoLevel);

    QSignalBlocker block(dbSelect);
    if (!twoLevel) {
        dbSelect->clear();
        cachedDbs.clear();
        syncSelectToolTip(dbSelect);
        return;
    }

    const QString wanted = !preferredDatabase.trimmed().isEmpty()
                               ? preferredDatabase.trimmed()
                               : profileOpt->database.trimmed();
    QStringList items = cachedDbs;
    if (!profileOpt->database.trimmed().isEmpty() && !items.contains(profileOpt->database.trimmed(), Qt::CaseInsensitive))
        items.append(profileOpt->database.trimmed());
    if (!wanted.isEmpty() && !items.contains(wanted, Qt::CaseInsensitive))
        items.append(wanted);

    dbSelect->clear();
    const QIcon dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
    for (int i = 0; i < int(items.size()); ++i)
        dbSelect->addItem(dbIcon, items.at(i), items.at(i));

    if (!wanted.isEmpty()) {
        const int idx = quesail::ui::findComboDataCaseInsensitive(dbSelect, wanted);
        if (idx >= 0)
            dbSelect->setCurrentIndex(idx);
    } else if (dbSelect->count() > 0) {
        dbSelect->setCurrentIndex(0);
    }
    syncSelectToolTip(dbSelect);
}

void DataTransferPane::fetchEndpointDatabasesAsync(Side side,
                                                   const QString &preferredDatabase,
                                                   bool reloadSchemasAfter) {
    if (!sideUsesDatabaseSelector(side))
        return;
    const QString profileId = currentProfileId(side);
    const auto profileOpt = findProfile(profileId);
    if (!canAutoLoadMigrationProfileSilently(profileOpt))
        return;
    const auto authOpt = authenticateProfile(profileId);
    if (!authOpt)
        return;

    quint64 &seqRef = (side == Side::Source) ? sourceDbFetchSeq_ : targetDbFetchSeq_;
    const quint64 seq = ++seqRef;
    const QString wantedDb = !preferredDatabase.trimmed().isEmpty()
                                 ? preferredDatabase.trimmed()
                                 : selectedDatabase(side);
    QPointer<DataTransferPane> guard(this);
    quesail::ui::ScopeCatalogService::instance().fetchDatabases(
        *authOpt, true, this,
        [guard, side, profileId, seq, wantedDb, reloadSchemasAfter](const quesail::ui::ScopeListResult &res) {
            if (!guard)
                return;
            const quint64 curSeq = (side == Side::Source) ? guard->sourceDbFetchSeq_ : guard->targetDbFetchSeq_;
            if (seq != curSeq || guard->currentProfileId(side) != profileId)
                return;
            if (!res.error.isEmpty() || res.items.isEmpty())
                return;

            quesail::ui::ContextSelect *dbSelect =
                (side == Side::Source) ? guard->sourceDbSelect_ : guard->targetDbSelect_;
            QStringList &cachedDbs =
                (side == Side::Source) ? guard->discoveredSourceDatabases_ : guard->discoveredTargetDatabases_;
            if (!dbSelect)
                return;

            const QString beforeDb = guard->selectedDatabase(side);
            cachedDbs = res.items;
            const QString desired = !wantedDb.isEmpty() ? wantedDb : beforeDb;
            {
                QSignalBlocker block(dbSelect);
                dbSelect->clear();
                const QIcon dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
                for (int i = 0; i < int(res.items.size()); ++i)
                    dbSelect->addItem(dbIcon, res.items.at(i), res.items.at(i));
                if (!desired.isEmpty()) {
                    int idx = quesail::ui::findComboDataCaseInsensitive(dbSelect, desired);
                    if (idx < 0) {
                        dbSelect->addItem(dbIcon, desired, desired);
                        idx = dbSelect->count() - 1;
                    }
                    dbSelect->setCurrentIndex(idx);
                } else if (dbSelect->count() > 0) {
                    dbSelect->setCurrentIndex(0);
                }
            }
            syncSelectToolTip(dbSelect);
            const QString afterDb = guard->selectedDatabase(side);
            if (reloadSchemasAfter || afterDb.compare(beforeDb, Qt::CaseInsensitive) != 0) {
                guard->scheduleAutoLoadSchemasIfReady(
                    side == Side::Source ? SchemaDiscoveryScope::SourceOnly
                                         : SchemaDiscoveryScope::TargetOnly);
            }
        });
}

void DataTransferPane::onDatabaseChanged(Side side) {
    if (side == Side::Source) {
        discoveredSourceSchemas_.clear();
        sourceSchemaSummaries_.clear();
        checkedSourceSchemas_.clear();
        QSignalBlocker b(sourceSchemaSelect_);
        sourceSchemaSelect_->clear();
        rebuildMultiSchemaMenu();
        syncMultiSchemaButtonLabel();
        invalidateAssessmentResults();
    } else {
        discoveredTargetSchemas_.clear();
        lastTargetInspection_.reset();
        QSignalBlocker b(targetSchemaSelect_);
        targetSchemaSelect_->clear();
        applyBadgeStyle(targetStatusBadge_, QStringLiteral("未选择"), QStringLiteral("neutral"));
    }
    syncSelectToolTip(side == Side::Source ? sourceDbSelect_ : targetDbSelect_);
    syncSelectToolTip(side == Side::Source ? sourceSchemaSelect_ : targetSchemaSelect_);
    updateActionStates();
    scheduleAutoLoadSchemasIfReady(side == Side::Source ? SchemaDiscoveryScope::SourceOnly
                                                        : SchemaDiscoveryScope::TargetOnly);
}

void DataTransferPane::setSourceSelection(const QString &profileId,
                                          const QString &schema,
                                          const QString &database) {
    int idx = sourceConnSelect_->findData(profileId);
    if (idx < 0 && !profileId.isEmpty() && crossProjectCheck_ && !crossProjectCheck_->isChecked()) {
        QSignalBlocker cb(crossProjectCheck_);
        crossProjectCheck_->setChecked(true);
        populateConnections();
        idx = sourceConnSelect_->findData(profileId);
    }
    if (idx >= 0) {
        QSignalBlocker b(sourceConnSelect_);
        sourceConnSelect_->setCurrentIndex(idx);
    }
    syncEndpointDatabaseControls(Side::Source, database);
    if (!schema.isEmpty()) {
        QSignalBlocker b(sourceSchemaSelect_);
        int sIdx = sourceSchemaSelect_->findData(schema);
        if (sIdx < 0) {
            sourceSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), schema, schema);
            sIdx = sourceSchemaSelect_->count() - 1;
        }
        sourceSchemaSelect_->setCurrentIndex(sIdx);
        checkedSourceSchemas_.clear();
        checkedSourceSchemas_.insert(schema);
        syncMultiSchemaButtonLabel();
    } else {
        onConnectionChanged(Side::Source);
    }
    if (!schema.isEmpty() && sideUsesDatabaseSelector(Side::Source))
        fetchEndpointDatabasesAsync(Side::Source, database, false);
    syncSelectToolTip(sourceConnSelect_);
    syncSelectToolTip(sourceDbSelect_);
    syncSelectToolTip(sourceSchemaSelect_);
    updateActionStates();
}

void DataTransferPane::setTargetSelection(const QString &profileId,
                                          const QString &schema,
                                          const QString &database) {
    int idx = targetConnSelect_->findData(profileId);
    if (idx < 0 && !profileId.isEmpty() && crossProjectCheck_ && !crossProjectCheck_->isChecked()) {
        QSignalBlocker cb(crossProjectCheck_);
        crossProjectCheck_->setChecked(true);
        populateConnections();
        idx = targetConnSelect_->findData(profileId);
    }
    if (idx >= 0) {
        QSignalBlocker b(targetConnSelect_);
        targetConnSelect_->setCurrentIndex(idx);
    }
    syncEndpointDatabaseControls(Side::Target, database);
    if (!schema.isEmpty()) {
        customTargetSchema_ = schema;
        QSignalBlocker b(targetSchemaSelect_);
        int tIdx = targetSchemaSelect_->findData(schema);
        if (tIdx < 0) {
            targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), schema, schema);
            tIdx = targetSchemaSelect_->count() - 1;
        }
        targetSchemaSelect_->setCurrentIndex(tIdx);
        const bool exists = discoveredTargetSchemas_.contains(schema, Qt::CaseInsensitive);
        applyBadgeStyle(targetStatusBadge_,
                        exists ? QStringLiteral("已存在") : QStringLiteral("将自动创建"),
                        exists ? QStringLiteral("success") : QStringLiteral("warning"));
    } else {
        onConnectionChanged(Side::Target);
    }
    if (!schema.isEmpty() && sideUsesDatabaseSelector(Side::Target))
        fetchEndpointDatabasesAsync(Side::Target, database, false);
    syncSelectToolTip(targetConnSelect_);
    syncSelectToolTip(targetDbSelect_);
    syncSelectToolTip(targetSchemaSelect_);
    updateActionStates();
}

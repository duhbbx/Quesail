#include "data_transfer_internal.hpp"

using namespace quesail::desktop::data_transfer_detail;

void DataTransferPane::populateConnections() {
    const QString prevSrc = currentProfileId(Side::Source);
    const QString prevDst = currentProfileId(Side::Target);

    QSignalBlocker srcBlock(sourceConnSelect_);
    QSignalBlocker dstBlock(targetConnSelect_);
    sourceConnSelect_->clear();
    targetConnSelect_->clear();

    if (profiles_) {
        for (const auto &profile : *profiles_) {
            if (quesail::isCommandDatabase(profile.driver) || quesail::isNonDatabaseConnection(profile.driver))
                continue;
            const QIcon icon = quesail::ui::connectionListIcon(profile.driver);
            const QString label = profile.name.isEmpty() ? profile.database : profile.name;
            sourceConnSelect_->addItem(icon, label, profile.id);
            targetConnSelect_->addItem(icon, label, profile.id);
        }
    }

    if (!prevSrc.isEmpty()) {
        const int idx = sourceConnSelect_->findData(prevSrc);
        if (idx >= 0)
            sourceConnSelect_->setCurrentIndex(idx);
    }
    if (!prevDst.isEmpty()) {
        const int idx = targetConnSelect_->findData(prevDst);
        if (idx >= 0)
            targetConnSelect_->setCurrentIndex(idx);
    } else if (targetConnSelect_->count() > 1 && sourceConnSelect_->currentIndex() == 0) {
        targetConnSelect_->setCurrentIndex(1);
    }

    onConnectionChanged(Side::Source);
    onConnectionChanged(Side::Target);
    syncSelectToolTip(sourceConnSelect_);
    syncSelectToolTip(targetConnSelect_);
}

void DataTransferPane::onConnectionChanged(Side side) {
    const auto profileOpt = findProfile(currentProfileId(side));
    syncEndpointDatabaseControls(side);
    if (side == Side::Source) {
        discoveredSourceSchemas_.clear();
        sourceSchemaSummaries_.clear();
        checkedSourceSchemas_.clear();
        QSignalBlocker b(sourceSchemaSelect_);
        sourceSchemaSelect_->clear();
        if (profileOpt) {
            const QString hint = defaultSchemaHintForProfile(*profileOpt);
            if (!hint.isEmpty()) {
                sourceSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), hint, hint);
                discoveredSourceSchemas_ << hint;
                checkedSourceSchemas_.insert(hint);
            }
        }
        rebuildMultiSchemaMenu();
        syncMultiSchemaButtonLabel();
    } else {
        discoveredTargetSchemas_.clear();
        lastTargetInspection_.reset();
        QSignalBlocker b(targetSchemaSelect_);
        targetSchemaSelect_->clear();
        if (profileOpt) {
            const QString hint = defaultSchemaHintForProfile(*profileOpt);
            if (!hint.isEmpty()) {
                targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), hint, hint);
                discoveredTargetSchemas_ << hint;
            }
            for (const QString &srcSchema : selectedSourceSchemas()) {
                if (!srcSchema.isEmpty() && targetSchemaSelect_->findData(srcSchema) < 0) {
                    targetSchemaSelect_->addItem(
                        quesail::ui::objectIcon(QStringLiteral("schema")),
                        quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(srcSchema),
                        srcSchema);
                }
            }
            if (!customTargetSchema_.isEmpty() && !discoveredTargetSchemas_.contains(customTargetSchema_, Qt::CaseInsensitive) &&
                targetSchemaSelect_->findData(customTargetSchema_) < 0) {
                targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")),
                                             quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(customTargetSchema_),
                                             customTargetSchema_);
                targetSchemaSelect_->setCurrentIndex(targetSchemaSelect_->count() - 1);
            }
            const QString curTgt = selectedTargetSchema();
            if (!curTgt.isEmpty()) {
                const bool exists = discoveredTargetSchemas_.contains(curTgt, Qt::CaseInsensitive);
                applyBadgeStyle(targetStatusBadge_,
                                exists ? QStringLiteral("已存在") : QStringLiteral("将自动创建"),
                                exists ? QStringLiteral("success") : QStringLiteral("warning"));
            } else {
                applyBadgeStyle(targetStatusBadge_, QStringLiteral("未选择"), QStringLiteral("neutral"));
            }
        } else {
            applyBadgeStyle(targetStatusBadge_, QStringLiteral("未选择"), QStringLiteral("neutral"));
        }
    }
    syncSelectToolTip(side == Side::Source ? sourceSchemaSelect_ : targetSchemaSelect_); updateActionStates(); fetchEndpointDatabasesAsync(side);
}

void DataTransferPane::loadSourceSchemas(bool autoAssess) {
    if (busy_ || externalBusy_)
        return;

    const auto srcProfile = authenticateEndpointProfile(Side::Source);
    if (!srcProfile)
        return;
    if (sideUsesDatabaseSelector(Side::Source) && discoveredSourceDatabases_.isEmpty())
        fetchEndpointDatabasesAsync(Side::Source, {}, false);

    std::optional<quesail::ConnectionProfile> dstProfile;
    const QString dstId = currentProfileId(Side::Target);
    if (canAutoLoadMigrationProfileSilently(findProfile(dstId)))
        dstProfile = authenticateEndpointProfile(Side::Target);
    if (dstProfile && sideUsesDatabaseSelector(Side::Target) && discoveredTargetDatabases_.isEmpty())
        fetchEndpointDatabasesAsync(Side::Target, {}, false);

    cancelBackgroundSchemaDiscovery();
    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    struct Outcome { QVector<quesail::MigrationSchemaSummary> srcSchemas, dstSchemas; QString error; };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);
    auto *thread = QThread::create([src = *srcProfile, dstProfile, cancel, out] {
        try {
            out->srcSchemas = quesail::discoverMigrationSchemas(src, cancel);
            if (dstProfile && !(cancel && cancel->load()))
                out->dstSchemas = (dstProfile->id == src.id && dstProfile->database == src.database) ? out->srcSchemas : quesail::discoverMigrationSchemas(*dstProfile, cancel);
        } catch (const std::exception &e) { out->error = QString::fromUtf8(e.what()); }
        catch (...) { out->error = quesail::trText(QStringLiteral("未知内部异常")); }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, guarded, out, autoAssess, dstProfile] {
        if (!guarded) return;
        setTaskBusy(false); activeCancel_.reset(); activeThread_.clear();
        if (!out->error.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("加载 Schema 失败"), out->error);
            updateActionStates(); return;
        }
        sourceSchemaSummaries_ = out->srcSchemas;
        populateSourceSchemaSelector(sourceSchemaSelect_, sourceSchemaSummaries_,
                                     discoveredSourceSchemas_, checkedSourceSchemas_);
        rebuildMultiSchemaMenu(); syncMultiSchemaButtonLabel();
        if (dstProfile) {
            discoveredTargetSchemas_.clear();
            for (const auto &s : out->dstSchemas) discoveredTargetSchemas_ << s.name;
            const QString preferred = selectedTargetSchema().isEmpty()
                                          ? sourceSchemaSelect_->currentData().toString() : selectedTargetSchema();
            populateTargetSchemaSelector(targetSchemaSelect_, discoveredTargetSchemas_,
                                         selectedSourceSchemas(), customTargetSchema_, preferred);
        }
        refreshTargetInspection(); updateActionStates();
        if (autoAssess) collectPortraitAndStrategy(false);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::loadTargetSchemas(const QString &preferredSchema) {
    if (busy_ || externalBusy_) return;
    const auto dstProfile = authenticateEndpointProfile(Side::Target);
    if (!dstProfile) return;
    if (sideUsesDatabaseSelector(Side::Target) && discoveredTargetDatabases_.isEmpty())
        fetchEndpointDatabasesAsync(Side::Target, {}, false);
    cancelBackgroundSchemaDiscovery();
    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    struct Outcome { QVector<quesail::MigrationSchemaSummary> schemas; QString error; };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);
    auto *thread = QThread::create([dst = *dstProfile, cancel, out] {
        try { out->schemas = quesail::discoverMigrationSchemas(dst, cancel); }
        catch (const std::exception &e) { out->error = QString::fromUtf8(e.what()); }
        catch (...) { out->error = quesail::trText(QStringLiteral("未知内部异常")); }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, guarded, out, preferredSchema] {
        if (!guarded) return;
        setTaskBusy(false); activeCancel_.reset(); activeThread_.clear();
        if (!out->error.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("加载目标 Schema 失败"), out->error);
            updateActionStates(); return;
        }
        discoveredTargetSchemas_.clear();
        for (const auto &s : out->schemas) discoveredTargetSchemas_ << s.name;
        populateTargetSchemaSelector(targetSchemaSelect_, discoveredTargetSchemas_,
                                     selectedSourceSchemas(), customTargetSchema_,
                                     !preferredSchema.isEmpty() ? preferredSchema : selectedTargetSchema());
        refreshTargetInspection(); updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::cancelBackgroundSchemaDiscovery() {
    ++schemaDiscoveryGeneration_;
    if (schemaDiscoveryCancel_)
        schemaDiscoveryCancel_->store(true);
}

void DataTransferPane::scheduleAutoLoadSchemasIfReady(SchemaDiscoveryScope scope) {
    if (isShowingTaskList() || isTaskArchived() || busy_ || externalBusy_)
        return;
    if (schemaAutoLoadScheduled_) {
        if (pendingAutoLoadScope_ != scope)
            pendingAutoLoadScope_ = SchemaDiscoveryScope::Both;
        return;
    }
    schemaAutoLoadScheduled_ = true;
    pendingAutoLoadScope_ = scope;
    QTimer::singleShot(0, this, [this] {
        schemaAutoLoadScheduled_ = false;
        startBackgroundSchemaDiscovery(pendingAutoLoadScope_);
    });
}

void DataTransferPane::startBackgroundSchemaDiscovery(SchemaDiscoveryScope scope) {
    if (isShowingTaskList() || isTaskArchived() || busy_ || externalBusy_)
        return;
    const bool wantSrc = (scope != SchemaDiscoveryScope::TargetOnly);
    const bool wantDst = (scope != SchemaDiscoveryScope::SourceOnly);
    std::optional<quesail::ConnectionProfile> srcProfile;
    std::optional<quesail::ConnectionProfile> dstProfile;
    if (wantSrc && canAutoLoadMigrationProfileSilently(findProfile(currentProfileId(Side::Source))))
        srcProfile = authenticateEndpointProfile(Side::Source);
    if (wantDst && canAutoLoadMigrationProfileSilently(findProfile(currentProfileId(Side::Target))))
        dstProfile = authenticateEndpointProfile(Side::Target);
    if (!srcProfile && !dstProfile)
        return;
    cancelBackgroundSchemaDiscovery();
    const quint64 gen = schemaDiscoveryGeneration_;
    schemaDiscoveryCancel_ = quesail::cancellation();
    const auto cancel = schemaDiscoveryCancel_;
    struct Outcome {
        QVector<quesail::MigrationSchemaSummary> srcSchemas;
        QVector<quesail::MigrationSchemaSummary> dstSchemas;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);
    const QString srcId = srcProfile ? srcProfile->id : QString{}, dstId = dstProfile ? dstProfile->id : QString{};
    const QString srcDb = srcProfile ? srcProfile->database : QString{}, dstDb = dstProfile ? dstProfile->database : QString{};
    auto *thread = QThread::create([srcProfile, dstProfile, cancel, out] {
        try {
            if (srcProfile && !(cancel && cancel->load())) out->srcSchemas = quesail::discoverMigrationSchemas(*srcProfile, cancel);
            if (dstProfile && !(cancel && cancel->load())) out->dstSchemas = (srcProfile && dstProfile->id == srcProfile->id && dstProfile->database == srcProfile->database) ? out->srcSchemas : quesail::discoverMigrationSchemas(*dstProfile, cancel);
        } catch (...) {}
    });
    schemaDiscoveryThread_ = thread;
    connect(thread, &QThread::finished, this, [this, guarded, gen, thread, out, srcId, dstId, srcDb, dstDb] {
        if (!guarded) return;
        if (schemaDiscoveryThread_ == thread) { schemaDiscoveryThread_.clear(); schemaDiscoveryCancel_.reset(); }
        if (gen != schemaDiscoveryGeneration_) return;
        if (!srcId.isEmpty() && currentProfileId(Side::Source) == srcId && (!sideUsesDatabaseSelector(Side::Source) || selectedDatabase(Side::Source) == srcDb) && !out->srcSchemas.isEmpty()) {
            sourceSchemaSummaries_ = out->srcSchemas; populateSourceSchemaSelector(sourceSchemaSelect_, sourceSchemaSummaries_, discoveredSourceSchemas_, checkedSourceSchemas_);
            rebuildMultiSchemaMenu(); syncMultiSchemaButtonLabel();
        }
        if (!dstId.isEmpty() && currentProfileId(Side::Target) == dstId && (!sideUsesDatabaseSelector(Side::Target) || selectedDatabase(Side::Target) == dstDb) && !out->dstSchemas.isEmpty()) {
            discoveredTargetSchemas_.clear();
            for (const auto &s : out->dstSchemas)
                discoveredTargetSchemas_ << s.name;
            const QString preferred = selectedTargetSchema().isEmpty()
                                          ? sourceSchemaSelect_->currentData().toString()
                                          : selectedTargetSchema();
            populateTargetSchemaSelector(targetSchemaSelect_, discoveredTargetSchemas_,
                                         selectedSourceSchemas(), customTargetSchema_, preferred);
        }
        if (!busy_ && !externalBusy_ && !selectedTargetSchema().isEmpty())
            refreshTargetInspection();
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::refreshTargetInspection() {
    const QString targetSchema = selectedTargetSchema();
    const auto dstProfileOpt = findProfile(currentProfileId(Side::Target));
    if (!dstProfileOpt || targetSchema.isEmpty()) {
        lastTargetInspection_.reset();
        applyBadgeStyle(targetStatusBadge_, QStringLiteral("未选择"), QStringLiteral("neutral"));
        return;
    }

    const bool canInspectSilently = canAutoLoadMigrationProfileSilently(dstProfileOpt);

    if (!canInspectSilently || busy_ || externalBusy_) {
        const bool exists = discoveredTargetSchemas_.contains(targetSchema, Qt::CaseInsensitive);
        applyBadgeStyle(targetStatusBadge_,
                        exists ? QStringLiteral("已存在") : QStringLiteral("将自动创建"),
                        exists ? QStringLiteral("success") : QStringLiteral("warning"));
        return;
    }

    const auto authProfile = authenticateEndpointProfile(Side::Target);
    if (!authProfile)
        return;

    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    auto out = std::make_shared<quesail::TargetSchemaInspection>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([dst = *authProfile, targetSchema, cancel, out] {
        try {
            *out = quesail::inspectTargetSchema(dst, targetSchema, cancel);
        } catch (const std::exception &) {
        } catch (...) {
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, targetSchema, env = authProfile->environment] {
        if (!guarded)
            return;
        activeCancel_.reset();
        activeThread_.clear();
        if (selectedTargetSchema() != targetSchema)
            return;
        lastTargetInspection_ = *out;
        if (out->exists) {
            const QString badgeKind = (env == quesail::ConnectionEnvironment::Production)
                                          ? QStringLiteral("prod")
                                          : QStringLiteral("success");
            applyBadgeStyle(targetStatusBadge_,
                            quesail::trText(QStringLiteral("已存在 · %1 对象")).arg(out->existingObjectCount),
                            badgeKind);
        } else {
            applyBadgeStyle(targetStatusBadge_, QStringLiteral("将自动创建"), QStringLiteral("warning"));
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::promptCustomTargetSchema() {
    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("新建目标 Schema"));
    auto *layout = new QVBoxLayout(&dlg);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);

    auto *hint = new QLabel(QStringLiteral("输入要在目标端创建或映射的 Schema / 数据库名称："), &dlg);
    hint->setWordWrap(true);
    auto *input = new quesail::ui::TextInput(&dlg);
    input->setObjectName(QStringLiteral("transferCustomTargetSchemaInput"));
    input->setPlaceholderText(QStringLiteral("例如 analytics_migrated"));
    if (!customTargetSchema_.isEmpty())
        input->setText(customTargetSchema_);
    else if (!selectedSourceSchemas().isEmpty())
        input->setText(selectedSourceSchemas().first() + QStringLiteral("_migrated"));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    if (auto *ok = buttons->button(QDialogButtonBox::Ok)) {
        ok->setText(QStringLiteral("确定"));
        ok->setProperty("primary", true);
    }
    if (auto *cancel = buttons->button(QDialogButtonBox::Cancel))
        cancel->setText(QStringLiteral("取消"));

    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    layout->addWidget(hint);
    layout->addWidget(input);
    layout->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return;

    const QString name = input->text().trimmed();
    if (name.isEmpty())
        return;

    customTargetSchema_ = name;
    {
        QSignalBlocker b(targetSchemaSelect_);
        int idx = targetSchemaSelect_->findData(name);
        if (idx < 0) {
            const bool exists = discoveredTargetSchemas_.contains(name, Qt::CaseInsensitive);
            const QString label = exists ? name : quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(name);
            targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), label, name);
            idx = targetSchemaSelect_->count() - 1;
        }
        targetSchemaSelect_->setCurrentIndex(idx);
    }
    refreshTargetInspection();
    updateActionStates();
}

void DataTransferPane::rebuildMultiSchemaMenu() {
    multiSchemaMenu_->clear();
    if (discoveredSourceSchemas_.isEmpty()) {
        auto *act = multiSchemaMenu_->addAction(quesail::trText(schemaDiscoveryThread_ ? QStringLiteral("正在加载 Schema") : QStringLiteral("认证并加载 Schema")));
        act->setEnabled(!schemaDiscoveryThread_); if (!schemaDiscoveryThread_) connect(act, &QAction::triggered, this, [this] { loadSourceSchemas(false); });
        return;
    }

    auto *filterWidget = new QWidget(multiSchemaMenu_);
    auto *filterLayout = new QHBoxLayout(filterWidget);
    filterLayout->setContentsMargins(6, 4, 6, 4);
    auto *filterEdit = new quesail::ui::TextInput(filterWidget);
    filterEdit->setPlaceholderText(QStringLiteral("筛选 Schema"));
    filterEdit->setClearButtonEnabled(true);
    filterLayout->addWidget(filterEdit);

    auto *filterAct = new QWidgetAction(multiSchemaMenu_);
    filterAct->setDefaultWidget(filterWidget);
    multiSchemaMenu_->addAction(filterAct);
    multiSchemaMenu_->addSeparator();

    QVector<QAction *> schemaActions;
    for (const QString &schema : discoveredSourceSchemas_) {
        auto *act = multiSchemaMenu_->addAction(schema);
        act->setCheckable(true);
        act->setChecked(checkedSourceSchemas_.contains(schema));
        connect(act, &QAction::toggled, this, [this, schema](bool checked) {
            if (checked)
                checkedSourceSchemas_.insert(schema);
            else
                checkedSourceSchemas_.remove(schema);
            syncMultiSchemaButtonLabel();
            invalidateAssessmentResults();
            updateActionStates();
        });
        schemaActions.push_back(act);
    }

    multiSchemaMenu_->addSeparator();
    auto *selectAllAct = multiSchemaMenu_->addAction(QStringLiteral("全选"));
    connect(selectAllAct, &QAction::triggered, this, [this] {
        for (const QString &s : discoveredSourceSchemas_)
            checkedSourceSchemas_.insert(s);
        rebuildMultiSchemaMenu();
        syncMultiSchemaButtonLabel();
        invalidateAssessmentResults();
        updateActionStates();
    });
    auto *clearAct = multiSchemaMenu_->addAction(QStringLiteral("清空多选"));
    connect(clearAct, &QAction::triggered, this, [this] {
        checkedSourceSchemas_.clear();
        const QString single = sourceSchemaSelect_->currentData().toString();
        if (!single.isEmpty())
            checkedSourceSchemas_.insert(single);
        rebuildMultiSchemaMenu();
        syncMultiSchemaButtonLabel();
        invalidateAssessmentResults();
        updateActionStates();
    });

    connect(filterEdit, &QLineEdit::textChanged, multiSchemaMenu_, [schemaActions](const QString &text) {
        const QString needle = text.trimmed();
        for (QAction *act : schemaActions) {
            act->setVisible(needle.isEmpty() || act->text().contains(needle, Qt::CaseInsensitive));
        }
    });
}

void DataTransferPane::syncMultiSchemaButtonLabel() {
    multiSchemaButton_->setText(quesail::trText(QStringLiteral("多 Schema (%1)")).arg(checkedSourceSchemas_.size()));
}

QStringList DataTransferPane::selectedSourceSchemas() const {
    if (!checkedSourceSchemas_.isEmpty()) {
        QStringList out;
        for (const QString &s : discoveredSourceSchemas_) {
            if (checkedSourceSchemas_.contains(s))
                out << s;
        }
        for (const QString &s : checkedSourceSchemas_) {
            if (!out.contains(s))
                out << s;
        }
        if (!out.isEmpty())
            return out;
    }
    const QString single = sourceSchemaSelect_->currentData().toString().trimmed();
    return single.isEmpty() ? QStringList{} : QStringList{single};
}

QString DataTransferPane::selectedTargetSchema() const {
    return targetSchemaSelect_->currentData().toString().trimmed();
}

void DataTransferPane::swapSides() {
    if (busy_ || externalBusy_)
        return;

    const QString srcId = currentProfileId(Side::Source), dstId = currentProfileId(Side::Target);
    const QString srcDb = selectedDatabase(Side::Source), dstDb = selectedDatabase(Side::Target);
    const QString srcSchema = selectedSourceSchemas().isEmpty() ? QString{} : selectedSourceSchemas().first();
    const QString dstSchema = selectedTargetSchema();
    {
        QSignalBlocker b1(sourceConnSelect_), b2(targetConnSelect_);
        if (const int sIdx = sourceConnSelect_->findData(dstId); sIdx >= 0) sourceConnSelect_->setCurrentIndex(sIdx);
        if (const int tIdx = targetConnSelect_->findData(srcId); tIdx >= 0) targetConnSelect_->setCurrentIndex(tIdx);
    }
    setSourceSelection(dstId, dstSchema, dstDb);
    setTargetSelection(srcId, srcSchema, srcDb);
    invalidateAssessmentResults(); updateActionStates(); scheduleAutoLoadSchemasIfReady(SchemaDiscoveryScope::Both);
}

// ============================================================================
// Page 1 Actions: Portrait, Strategy, Pre-Checks, Checkpoints, PDF
// ============================================================================
bool DataTransferPane::hasSourcePortrait() const {
    return currentPortrait_.databaseKind != quesail::DatabaseKind::Unknown;
}
bool DataTransferPane::hasPreChecks() const { return !currentPreChecks_.isEmpty(); }
int DataTransferPane::unresolvedPreCheckBlockerCount() const {
    return countUnresolvedPreCheckBlockers(currentPreChecks_);
}
bool DataTransferPane::isAssessmentGateSatisfied() const {
    return isTaskArchived() || !lastReport_.objects.isEmpty() || !currentCheckpoint_.taskId.isEmpty() ||
           (hasSourcePortrait() && hasPreChecks() && unresolvedPreCheckBlockerCount() == 0);
}
QString DataTransferPane::assessmentGateBlockReason() const {
    return assessmentGateBlockReasonText(hasSourcePortrait(), hasPreChecks(), unresolvedPreCheckBlockerCount());
}
void DataTransferPane::invalidateAssessmentResults() {
    if (!hasSourcePortrait() && !hasPreChecks() && currentTargetPortrait_.databaseKind == quesail::DatabaseKind::Unknown)
        return;
    currentPortrait_ = {}; currentTargetPortrait_ = {}; currentStrategy_ = {};
    currentPreChecks_.clear(); lastAiAssessAdvice_.reset();
    if (preCheckModel_) preCheckModel_->refresh();
    if (preCheckDetailText_) preCheckDetailText_->clear();
    refreshPortraitView(); refreshTargetPortraitView(); updatePage2SummaryBadges();
    updateActionStates();
}
void DataTransferPane::focusFirstPreCheckBlockerWithWarning() {
    if (assessTabs_ && preCheckTab_) assessTabs_->setCurrentWidget(preCheckTab_);
    const int row = firstUnresolvedPreCheckBlockerRow(currentPreChecks_);
    if (preCheckTableView_ && row >= 0) preCheckTableView_->selectRow(row);
    quesail::ui::MessageDialog::warning(this, QStringLiteral("迁移前检查"), assessmentGateBlockReason());
}
void DataTransferPane::handleAssessNextClicked() {
    if (busy_ || externalBusy_ || isTaskArchived()) return;
    if (!hasSourcePortrait()) { collectPortraitAndStrategy(true); return; }
    if (!hasPreChecks()) { runPreChecksAsync(true); return; }
    if (unresolvedPreCheckBlockerCount() > 0) { focusFirstPreCheckBlockerWithWarning(); return; }
    setCurrentPageIndex(PageObjectsPolicy);
    if (currentPlan_.objects.isEmpty()) planObjectsAsync(false);
}

void DataTransferPane::collectPortraitAndStrategy(bool advanceToPage2) {
    if (busy_ || externalBusy_ || isTaskArchived()) return;
    const auto srcProfile = authenticateEndpointProfile(Side::Source);
    if (!srcProfile) return;
    const auto dstProfileOpt = findProfile(currentProfileId(Side::Target));
    const quesail::DatabaseKind targetKind = dstProfileOpt ? dstProfileOpt->driver : srcProfile->driver;
    std::optional<quesail::ConnectionProfile> dstAuthProfile;
    if (advanceToPage2) {
        if (!dstProfileOpt) return;
        dstAuthProfile = authenticateEndpointProfile(Side::Target);
        if (!dstAuthProfile) return;
    } else if (canAutoLoadMigrationProfileSilently(dstProfileOpt)) {
        dstAuthProfile = authenticateEndpointProfile(Side::Target);
    }
    const QStringList schemas = selectedSourceSchemas();
    const QString targetSchema = selectedTargetSchema();
    const double indexOverhead = indexOverheadSpin_ ? indexOverheadSpin_->value() : 1.3;
    const bool caseSensitive = currentCaseSensitiveMatchingFromUi();
    currentTask_.status = quesail::MigrationTaskStatus::Profiling;
    updateTaskStatusBadge();
    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    struct Outcome {
        quesail::SourceDatabasePortrait portrait;
        quesail::TargetDatabasePortrait targetPortrait;
        quesail::MigrationStrategy strategy;
        QVector<quesail::PreCheckItem> checks;
        bool hasTargetPortrait = false, hasPreChecks = false;
        QString error;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);
    auto *thread = QThread::create([src = *srcProfile, schemas, targetKind, dstAuthProfile,
                                    targetSchema, indexOverhead, caseSensitive, advanceToPage2, cancel, out] {
        try {
            out->portrait = quesail::collectSourcePortrait(src, schemas, targetKind, cancel);
            if (!(cancel && cancel->load()))
                out->strategy = quesail::generateMigrationStrategy(out->portrait, targetKind);
            if (dstAuthProfile && !(cancel && cancel->load())) {
                out->targetPortrait = quesail::collectTargetPortrait(
                    *dstAuthProfile, targetSchema, &out->portrait, indexOverhead, cancel);
                out->hasTargetPortrait = true;
            }
            if (advanceToPage2 && dstAuthProfile && !(cancel && cancel->load())) {
                out->checks = quesail::runMigrationPreChecks(
                    src, schemas, *dstAuthProfile, targetSchema, &out->portrait, true,
                    cancel, indexOverhead, caseSensitive);
                out->hasPreChecks = true;
            }
        } catch (const std::exception &e) { out->error = QString::fromUtf8(e.what()); }
        catch (...) { out->error = quesail::trText(QStringLiteral("未知内部异常")); }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, guarded, out, advanceToPage2] {
        if (!guarded) return;
        setTaskBusy(false); activeCancel_.reset(); activeThread_.clear();
        if (!out->error.isEmpty()) {
            currentTask_.status = quesail::MigrationTaskStatus::Pending;
            updateTaskStatusBadge();
            appendTaskLog(QStringLiteral("S1"), QStringLiteral("ERROR"), {}, out->error);
            quesail::ui::MessageDialog::warning(this, QStringLiteral("采集源库画像失败"), out->error);
            updateActionStates(); return;
        }
        currentPortrait_ = std::move(out->portrait);
        currentStrategy_ = std::move(out->strategy);
        if (out->hasTargetPortrait) currentTargetPortrait_ = std::move(out->targetPortrait);
        if (out->hasPreChecks) {
            currentPreChecks_ = std::move(out->checks);
            preCheckModel_->refresh();
            if (!currentPreChecks_.isEmpty()) preCheckTableView_->selectRow(0);
            appendTaskLog(QStringLiteral("S3"), QStringLiteral("INFO"), selectedTargetSchema(),
                          quesail::trText(QStringLiteral("迁移前检查完成（共 %1 项）")).arg(currentPreChecks_.size()));
        }
        currentTask_.status = quesail::MigrationTaskStatus::Pending;
        appendTaskLog(QStringLiteral("S1"), QStringLiteral("INFO"),
                      selectedSourceSchemas().join(QStringLiteral(",")),
                      quesail::trText(QStringLiteral("采集源库画像完成（%1 对象，%2）"))
                          .arg(currentStrategy_.totalObjects)
                          .arg(quesail::formatMigrationBytes(currentPortrait_.totalEstimatedBytes)));
        if (out->hasTargetPortrait) {
            appendTaskLog(QStringLiteral("S2"), QStringLiteral("INFO"), selectedTargetSchema(),
                          quesail::trText(QStringLiteral("采集目标库画像完成（空间状态：%1）"))
                              .arg(currentTargetPortrait_.spaceStatus));
        }
        refreshPortraitView(); refreshTargetPortraitView(); updatePage2SummaryBadges();
        syncCurrentTaskSnapshot(); persistCurrentTask();
        refreshTaskSelector(); updateTaskStatusBadge(); updateActionStates();
        if (advanceToPage2) {
            if (unresolvedPreCheckBlockerCount() > 0) focusFirstPreCheckBlockerWithWarning();
            else if (isAssessmentGateSatisfied()) {
                setCurrentPageIndex(PageObjectsPolicy);
                if (currentPlan_.objects.isEmpty()) planObjectsAsync(false);
            }
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::collectTargetPortraitAsync() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto dstProfile = authenticateEndpointProfile(Side::Target);
    if (!dstProfile)
        return;

    const QString targetSchema = selectedTargetSchema();
    const double indexOverhead = indexOverheadSpin_ ? indexOverheadSpin_->value() : 1.3;
    const auto srcPortraitCopy = currentPortrait_;
    const bool hasSrcPortrait = (srcPortraitCopy.databaseKind != quesail::DatabaseKind::Unknown);

    currentTask_.status = quesail::MigrationTaskStatus::Profiling;
    updateTaskStatusBadge();

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    struct Outcome {
        quesail::TargetDatabasePortrait targetPortrait;
        QString error;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([dst = *dstProfile, targetSchema, srcPortraitCopy,
                                    hasSrcPortrait, indexOverhead, cancel, out] {
        try {
            out->targetPortrait = quesail::collectTargetPortrait(
                dst, targetSchema, hasSrcPortrait ? &srcPortraitCopy : nullptr, indexOverhead, cancel);
        } catch (const std::exception &e) {
            out->error = QString::fromUtf8(e.what());
        } catch (...) {
            out->error = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, targetSchema] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        if (!out->error.isEmpty()) {
            currentTask_.status = quesail::MigrationTaskStatus::Pending;
            updateTaskStatusBadge();
            appendTaskLog(QStringLiteral("S2"), QStringLiteral("ERROR"), targetSchema, out->error);
            quesail::ui::MessageDialog::warning(this, QStringLiteral("采集目标库画像失败"), out->error);
            updateActionStates();
            return;
        }

        currentTargetPortrait_ = std::move(out->targetPortrait);
        currentTask_.status = quesail::MigrationTaskStatus::Pending;
        appendTaskLog(QStringLiteral("S2"), QStringLiteral("INFO"), targetSchema,
                      quesail::trText(QStringLiteral("目标库画像完成（空间状态：%1）")).arg(currentTargetPortrait_.spaceStatus));
        refreshTargetPortraitView();
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::onIndexOverheadChanged() {
    if (!indexOverheadSpin_)
        return;
    const double factor = indexOverheadSpin_->value();
    if (currentTargetPortrait_.databaseKind != quesail::DatabaseKind::Unknown) {
        currentTargetPortrait_.indexOverheadFactor = factor;
        currentTargetPortrait_.estimatedRequiredBytes = static_cast<qint64>(
            std::llround(static_cast<double>(currentTargetPortrait_.sourceEstimatedBytes) * factor));
        if (currentTargetPortrait_.availableBytes >= 0 && currentTargetPortrait_.estimatedRequiredBytes > 0) {
            if (currentTargetPortrait_.availableBytes < currentTargetPortrait_.estimatedRequiredBytes) {
                currentTargetPortrait_.spaceStatus = QStringLiteral("不足");
            } else if (static_cast<double>(currentTargetPortrait_.availableBytes) <
                       static_cast<double>(currentTargetPortrait_.estimatedRequiredBytes) * 1.2) {
                currentTargetPortrait_.spaceStatus = QStringLiteral("警告");
            } else {
                currentTargetPortrait_.spaceStatus = QStringLiteral("充足");
            }
        }
        refreshTargetPortraitView();
    }
}

void DataTransferPane::runPreChecksAsync(bool advanceToPage2) {
    if (busy_ || externalBusy_ || isTaskArchived()) return;
    const auto srcProfile = authenticateEndpointProfile(Side::Source);
    if (!srcProfile) return;
    const auto dstProfile = authenticateEndpointProfile(Side::Target);
    if (!dstProfile) return;
    const QStringList srcSchemas = selectedSourceSchemas();
    const QString dstSchema = selectedTargetSchema();
    const auto portraitCopy = currentPortrait_;
    const bool hasPortrait = hasSourcePortrait();
    const double indexOverhead = indexOverheadSpin_ ? indexOverheadSpin_->value() : 1.3;
    const bool caseSensitive = currentCaseSensitiveMatchingFromUi();
    currentTask_.status = quesail::MigrationTaskStatus::PreChecking;
    updateTaskStatusBadge();
    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    struct Outcome {
        QVector<quesail::PreCheckItem> checks;
        quesail::TargetDatabasePortrait targetPortrait;
        bool hasTargetPortrait = false;
        QString error;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);
    auto *thread = QThread::create([src = *srcProfile, srcSchemas, dst = *dstProfile, dstSchema,
                                    portraitCopy, hasPortrait, indexOverhead, caseSensitive, cancel, out] {
        try {
            out->checks = quesail::runMigrationPreChecks(
                src, srcSchemas, dst, dstSchema, hasPortrait ? &portraitCopy : nullptr, true,
                cancel, indexOverhead, caseSensitive);
            if (!(cancel && cancel->load())) {
                out->targetPortrait = quesail::collectTargetPortrait(
                    dst, dstSchema, hasPortrait ? &portraitCopy : nullptr, indexOverhead, cancel);
                out->hasTargetPortrait = true;
            }
        } catch (const std::exception &e) { out->error = QString::fromUtf8(e.what()); }
        catch (...) { out->error = quesail::trText(QStringLiteral("未知内部异常")); }
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, guarded, out, dstSchema, advanceToPage2] {
        if (!guarded) return;
        setTaskBusy(false); activeCancel_.reset(); activeThread_.clear();
        if (!out->error.isEmpty()) {
            currentTask_.status = quesail::MigrationTaskStatus::Pending;
            updateTaskStatusBadge();
            appendTaskLog(QStringLiteral("S3"), QStringLiteral("ERROR"), dstSchema, out->error);
            quesail::ui::MessageDialog::warning(this, QStringLiteral("迁移前检查失败"), out->error);
            updateActionStates(); return;
        }
        currentPreChecks_ = std::move(out->checks);
        if (out->hasTargetPortrait) { currentTargetPortrait_ = std::move(out->targetPortrait); refreshTargetPortraitView(); }
        currentTask_.status = quesail::MigrationTaskStatus::Pending;
        appendTaskLog(QStringLiteral("S3"), QStringLiteral("INFO"), dstSchema,
                      quesail::trText(QStringLiteral("迁移前检查完成（共 %1 项）")).arg(currentPreChecks_.size()));
        preCheckModel_->refresh();
        if (preCheckTab_) assessTabs_->setCurrentWidget(preCheckTab_);
        if (!currentPreChecks_.isEmpty()) preCheckTableView_->selectRow(0);
        syncCurrentTaskSnapshot(); persistCurrentTask();
        refreshTaskSelector(); updateTaskStatusBadge(); updateActionStates();
        if (advanceToPage2) {
            if (unresolvedPreCheckBlockerCount() > 0) focusFirstPreCheckBlockerWithWarning();
            else if (isAssessmentGateSatisfied()) {
                setCurrentPageIndex(PageObjectsPolicy);
                if (currentPlan_.objects.isEmpty()) planObjectsAsync(false);
            }
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::forceOverrideSelectedPreCheck() {
    if (isTaskArchived())
        return;
    const auto idx = preCheckTableView_->currentIndex();
    if (!idx.isValid())
        return;
    auto *item = preCheckModel_->itemAt(idx.row());
    if (!item || !item->canForceOverride)
        return;
    item->userOverridden = !item->userOverridden;
    preCheckModel_->refresh();
    preCheckTableView_->selectRow(idx.row());
    syncCurrentTaskSnapshot();
    persistCurrentTask();
    updateActionStates();
}

void DataTransferPane::refreshPortraitView() {
    if (currentPortrait_.databaseKind == quesail::DatabaseKind::Unknown) {
        applyBadgeStyle(portraitEngineBadge_, quesail::trText(QStringLiteral("引擎：未采集")), QStringLiteral("neutral"));
        applyBadgeStyle(portraitCharsetBadge_, quesail::trText(QStringLiteral("字符集：-")), QStringLiteral("neutral"));
        applyBadgeStyle(portraitInstanceBadge_, quesail::trText(QStringLiteral("实例：-")), QStringLiteral("neutral"));
        applyBadgeStyle(portraitSizeBadge_, quesail::trText(QStringLiteral("规模：-")), QStringLiteral("neutral"));
    } else {
        const QString engineText = QStringLiteral("%1 %2")
                                       .arg(quesail::databaseKindName(currentPortrait_.databaseKind),
                                            currentPortrait_.version)
                                       .trimmed();
        applyBadgeStyle(portraitEngineBadge_, quesail::trText(QStringLiteral("引擎：%1")).arg(engineText), QStringLiteral("dev"));
        applyBadgeStyle(portraitCharsetBadge_,
                        quesail::trText(QStringLiteral("字符集：%1")).arg(currentPortrait_.charset.isEmpty() ? QStringLiteral("-") : currentPortrait_.charset),
                        QStringLiteral("neutral"));
        applyBadgeStyle(portraitInstanceBadge_,
                        quesail::trText(QStringLiteral("实例：%1")).arg(currentPortrait_.instanceName.isEmpty() ? QStringLiteral("-") : currentPortrait_.instanceName),
                        QStringLiteral("neutral"));
        applyBadgeStyle(portraitSizeBadge_,
                        quesail::trText(QStringLiteral("%1 对象 · %2"))
                            .arg(currentStrategy_.totalObjects)
                            .arg(quesail::formatMigrationBytes(currentPortrait_.totalEstimatedBytes)),
                        currentPortrait_.compatibilityRisks.isEmpty() ? QStringLiteral("success") : QStringLiteral("warning"));
    }

    const QString filterKey = portraitFilterSelect_->currentData().toString();
    portraitTableModel_->setPortrait(currentPortrait_, filterKey);

    QStringList lines;
    if (!currentStrategy_.targetInitRecommendations.isEmpty()) {
        lines << quesail::trText(QStringLiteral("【目标端初始化建议】"));
        for (const QString &rec : currentStrategy_.targetInitRecommendations)
            lines << QStringLiteral("  • ") + quesail::trText(rec);
        lines << QString{};
    }
    if (!currentStrategy_.recommendedOrder.isEmpty()) {
        lines << quesail::trText(QStringLiteral("【推荐依赖迁移顺序】"));
        for (int i = 0; i < currentStrategy_.recommendedOrder.size(); ++i)
            lines << QStringLiteral("  %1. %2").arg(i + 1).arg(quesail::trText(currentStrategy_.recommendedOrder[i]));
        lines << QString{};
    }
    if (currentStrategy_.totalObjects > 0) {
        lines << quesail::trText(QStringLiteral("【规模与耗时评估】"));
        lines << quesail::trText(QStringLiteral("  • 总对象数：%1 | 估算总数据量：%2 | 预计耗时：%3 ~ %4 秒"))
                     .arg(currentStrategy_.totalObjects)
                     .arg(quesail::formatMigrationBytes(currentStrategy_.totalEstimatedBytes))
                     .arg(currentStrategy_.estimatedMinSeconds)
                     .arg(currentStrategy_.estimatedMaxSeconds);
    }
    if (!currentStrategy_.incompatibleObjects.isEmpty()) {
        lines << QString{};
        lines << quesail::trText(QStringLiteral("【兼容性风险摘要 (%1 项)】")).arg(currentStrategy_.incompatibleObjects.size());
        for (const auto &r : currentStrategy_.incompatibleObjects) {
            lines << QStringLiteral("  • [%1] %2.%3 (%4): %5")
                         .arg(quesail::trText(r.recommendedHandling), r.schema, r.objectName,
                              quesail::trText(r.riskCategory), quesail::trText(r.detail));
        }
    }
    strategyText_->setPlainText(lines.join(QStringLiteral("\n")));
}

void DataTransferPane::refreshTargetPortraitView() {
    if (!targetPortraitSummaryText_ || !targetSpaceBadge_)
        return;

    if (currentTargetPortrait_.databaseKind == quesail::DatabaseKind::Unknown) {
        applyBadgeStyle(targetSpaceBadge_, QStringLiteral("空间评估：未评估"), QStringLiteral("neutral"));
        targetPortraitSummaryText_->clear();
        return;
    }

    const QString spaceStatus = currentTargetPortrait_.spaceStatus.trimmed().isEmpty()
                                    ? QStringLiteral("未知")
                                    : currentTargetPortrait_.spaceStatus;
    QString spaceKind = QStringLiteral("neutral");
    if (spaceStatus == QStringLiteral("充足"))
        spaceKind = QStringLiteral("success");
    else if (spaceStatus == QStringLiteral("警告"))
        spaceKind = QStringLiteral("warning");
    else if (spaceStatus == QStringLiteral("不足"))
        spaceKind = QStringLiteral("danger");
    applyBadgeStyle(targetSpaceBadge_, quesail::trText(QStringLiteral("空间状态：%1")).arg(spaceStatus), spaceKind);

    const QString srcCharset = currentPortrait_.charset.isEmpty() ? QStringLiteral("-") : currentPortrait_.charset;
    const QString dstCharset = currentTargetPortrait_.charset.isEmpty() ? QStringLiteral("-") : currentTargetPortrait_.charset;
    const QString srcCollation = currentPortrait_.collation.isEmpty() ? QStringLiteral("-") : currentPortrait_.collation;
    const QString dstCollation = currentTargetPortrait_.collation.isEmpty() ? QStringLiteral("-") : currentTargetPortrait_.collation;

    QString charsetCompare = quesail::trText(QStringLiteral("源库 %1 / 目标库 %2")).arg(srcCharset, dstCharset);
    if (!currentPortrait_.charset.isEmpty() && !currentTargetPortrait_.charset.isEmpty() &&
        currentPortrait_.charset.compare(currentTargetPortrait_.charset, Qt::CaseInsensitive) != 0) {
        charsetCompare += QStringLiteral(" (存在字符集差异，建议开启字段长度扩容)");
    }

    const QString availStr = currentTargetPortrait_.availableBytes >= 0
                                 ? quesail::formatMigrationBytes(currentTargetPortrait_.availableBytes)
                                 : QStringLiteral("未知");
    const QString tsCapStr = currentTargetPortrait_.tablespaceCapacityBytes >= 0
                                 ? quesail::formatMigrationBytes(currentTargetPortrait_.tablespaceCapacityBytes)
                                 : QStringLiteral("未知");

    QStringList lines;
    lines << QStringLiteral("【目标端基本信息】");
    lines << quesail::trText(QStringLiteral("  • 目标引擎：%1")).arg(quesail::databaseKindName(currentTargetPortrait_.databaseKind));
    lines << quesail::trText(QStringLiteral("  • 目标 Schema：%1 (%2)"))
                 .arg(currentTargetPortrait_.schemaName.isEmpty() ? QStringLiteral("默认") : currentTargetPortrait_.schemaName,
                      currentTargetPortrait_.exists
                          ? quesail::trText(QStringLiteral("已存在 · %1 个现有对象")).arg(currentTargetPortrait_.existingObjectCount)
                          : QStringLiteral("不存在 · 将自动创建"));
    if (!currentTargetPortrait_.existingObjects.isEmpty()) {
        lines << quesail::trText(QStringLiteral("  • 已有对象示例：%1"))
                     .arg(QStringList(currentTargetPortrait_.existingObjects.mid(0, 12)).join(QStringLiteral(", ")));
    }
    lines << QString{};
    lines << QStringLiteral("【字符集与排序规则对比】");
    lines << quesail::trText(QStringLiteral("  • 字符集对比：%1")).arg(charsetCompare);
    lines << quesail::trText(QStringLiteral("  • 排序规则对比：源库 %1 / 目标库 %2")).arg(srcCollation, dstCollation);
    lines << QString{};
    lines << QStringLiteral("【容量与空间评估】");
    lines << quesail::trText(QStringLiteral("  • 源库估算大小：%1")).arg(quesail::formatMigrationBytes(currentTargetPortrait_.sourceEstimatedBytes));
    lines << quesail::trText(QStringLiteral("  • 索引膨胀系数：%1x")).arg(QString::number(currentTargetPortrait_.indexOverheadFactor, 'f', 2));
    lines << quesail::trText(QStringLiteral("  • 预计所需空间：%1")).arg(quesail::formatMigrationBytes(currentTargetPortrait_.estimatedRequiredBytes));
    lines << quesail::trText(QStringLiteral("  • 目标可用空间：%1")).arg(availStr);
    lines << quesail::trText(QStringLiteral("  • 表空间容量：%1")).arg(tsCapStr);
    lines << quesail::trText(QStringLiteral("  • 空间状态：%1")).arg(spaceStatus);
    if (!currentTargetPortrait_.detail.trimmed().isEmpty()) {
        lines << QString{};
        lines << QStringLiteral("【诊断详情】");
        lines << QStringLiteral("  %1").arg(currentTargetPortrait_.detail);
    }

    targetPortraitSummaryText_->setPlainText(lines.join(QStringLiteral("\n")));
}

void DataTransferPane::exportAssessmentPdf() {
    const auto srcOpt = findProfile(currentProfileId(Side::Source));
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const QString srcName = srcOpt ? (srcOpt->name.isEmpty() ? srcOpt->database : srcOpt->name) : QStringLiteral("源库");
    const QString dstName = dstOpt ? (dstOpt->name.isEmpty() ? dstOpt->database : dstOpt->name) : QStringLiteral("目标库");

    const quesail::ui::ExportContext ctx = srcOpt
                                               ? quesail::ui::exportContext(*srcOpt, srcOpt->database,
                                                                            selectedSourceSchemas().value(0))
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出迁前评估报告 PDF"), ctx,
        QStringLiteral("迁移评估报告"), QStringLiteral("PDF 文档 (*.pdf)"));
    if (path.isEmpty())
        return;

    const QString html = quesail::renderAssessmentReportHtml(
        currentPortrait_, currentStrategy_, currentPreChecks_, srcName, dstName);
    QString err;
    if (!quesail::ui::exportHtmlReportToPdf(html, path, QStringLiteral("数据库迁移评估报告"), &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出评估报告失败"), err);
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出评估报告成功"),
                                            quesail::trText(QStringLiteral("评估报告已导出至：\n%1")).arg(path));
}

void DataTransferPane::exportAssessmentDocx() {
    const auto srcOpt = findProfile(currentProfileId(Side::Source));
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const QString srcName = srcOpt ? (srcOpt->name.isEmpty() ? srcOpt->database : srcOpt->name) : QStringLiteral("源库");
    const QString dstName = dstOpt ? (dstOpt->name.isEmpty() ? dstOpt->database : dstOpt->name) : QStringLiteral("目标库");

    const quesail::ui::ExportContext ctx = srcOpt
                                               ? quesail::ui::exportContext(*srcOpt, srcOpt->database,
                                                                            selectedSourceSchemas().value(0))
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出迁前评估报告 Word"), ctx,
        QStringLiteral("迁移评估报告"), QStringLiteral("Word 文档 (*.docx)"));
    if (path.isEmpty())
        return;

    const QString html = quesail::renderAssessmentReportHtml(
        currentPortrait_, currentStrategy_, currentPreChecks_, srcName, dstName);
    QString err;
    if (!quesail::ui::exportHtmlReportToDocx(html, path, QStringLiteral("数据库迁移评估报告"), &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出评估 Word 报告失败"), err);
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出评估报告成功"),
                                            quesail::trText(QStringLiteral("评估 Word 报告已导出至：\n%1")).arg(path));
}

void DataTransferPane::refreshCheckpointSelector() {
    savedCheckpoints_ = quesail::listMigrationCheckpoints(checkpointDirectory());
    QSignalBlocker b(checkpointSelect_);
    checkpointSelect_->clear();
    if (savedCheckpoints_.isEmpty()) {
        checkpointSelect_->addItem(QStringLiteral("暂无可恢复的迁移断点"), QString{});
    } else {
        for (const auto &ckpt : savedCheckpoints_) {
            const QString label = QStringLiteral("%1 (%2 → %3 · %4)")
                                      .arg(ckpt.taskId,
                                           ckpt.sourceSchemas.join(QStringLiteral(",")),
                                           ckpt.targetSchema,
                                           ckpt.updatedAt);
            checkpointSelect_->addItem(label, ckpt.taskId);
        }
    }
    updateActionStates();
}

void DataTransferPane::resumeSelectedCheckpoint() {
    const QString taskId = checkpointSelect_->currentData().toString().trimmed();
    if (taskId.isEmpty())
        return;
    quesail::MigrationCheckpoint ckpt;
    if (!quesail::loadMigrationCheckpoint(checkpointDirectory(), taskId, ckpt)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("加载断点失败"),
                                            QStringLiteral("无法读取选中的迁移断点文件。"));
        refreshCheckpointSelector();
        return;
    }
    currentCheckpoint_ = ckpt;
    if (!ckpt.sourceProfileId.isEmpty()) {
        setSourceSelection(ckpt.sourceProfileId,
                           ckpt.sourceSchemas.isEmpty() ? QString{} : ckpt.sourceSchemas.first(),
                           ckpt.sourceDatabase);
        checkedSourceSchemas_.clear();
        for (const QString &s : ckpt.sourceSchemas)
            checkedSourceSchemas_.insert(s);
        syncMultiSchemaButtonLabel();
    }
    if (!ckpt.targetProfileId.isEmpty())
        setTargetSelection(ckpt.targetProfileId, ckpt.targetSchema, ckpt.targetDatabase);
    setCurrentPageIndex(PageExecutionMonitor);
    startMigration(true);
}

void DataTransferPane::deleteSelectedCheckpoint() {
    const QString taskId = checkpointSelect_->currentData().toString().trimmed();
    if (taskId.isEmpty())
        return;
    const auto ans = quesail::ui::MessageDialog::question(
        this, QStringLiteral("删除迁移断点"),
        quesail::trText(QStringLiteral("确定删除断点「%1」吗？此操作不可撤销。")).arg(taskId),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;
    quesail::deleteMigrationCheckpoint(checkpointDirectory(), taskId);
    refreshCheckpointSelector();
}

// ============================================================================
// Page 2 Actions: Object Tree, Filters, Policies, Slicing
// ============================================================================
void DataTransferPane::rebuildObjectTree() {
    objectTree_->clear();

    auto countObjectEntries = [](const quesail::MigrationObjectPlan &obj) -> int {
        int n = 1;
        if (obj.kind == quesail::MigrationObjectKind::Table) {
            if (obj.migrateData)
                ++n;
            n += obj.subObjects.size();
        }
        return n;
    };

    int grandTotal = 0;
    QMap<QString, QMap<int, QMap<quesail::MigrationObjectKind, int>>> counts;
    for (const auto &obj : currentPlan_.objects) {
        const QString sc = obj.schema.isEmpty() ? QStringLiteral("默认") : obj.schema;
        const int st = quesail::migrationStageOrder(obj.kind);
        counts[sc][st][obj.kind] += 1;
        grandTotal += countObjectEntries(obj);
        if (obj.kind == quesail::MigrationObjectKind::Table) {
            if (obj.migrateData) {
                counts[sc][quesail::migrationStageOrder(quesail::MigrationObjectKind::TableData)]
                      [quesail::MigrationObjectKind::TableData] += 1;
            }
            for (const auto &sub : obj.subObjects) {
                counts[sc][quesail::migrationStageOrder(sub.kind)][sub.kind] += 1;
            }
        }
    }

    auto *rootItem = new QTreeWidgetItem(objectTree_, {quesail::trText(QStringLiteral("全部对象 (%1)")).arg(grandTotal)});
    rootItem->setIcon(0, quesail::ui::objectIcon(QStringLiteral("database")));
    rootItem->setData(0, Qt::UserRole, QString{});
    rootItem->setData(0, Qt::UserRole + 1, QString{});
    rootItem->setData(0, Qt::UserRole + 2, 0);

    for (auto scIt = counts.cbegin(); scIt != counts.cend(); ++scIt) {
        const bool isDefaultSchema = (scIt.key() == QStringLiteral("默认"));
        const QString schemaFilter = isDefaultSchema ? QString{} : scIt.key();
        const QString schemaLabel = isDefaultSchema ? quesail::trText(QStringLiteral("默认")) : scIt.key();
        int schemaTotal = 0;
        for (const auto &stageMap : scIt.value()) {
            for (const int cnt : stageMap)
                schemaTotal += cnt;
        }
        auto *schemaItem = new QTreeWidgetItem(
            rootItem, {QStringLiteral("%1 (%2)").arg(schemaLabel).arg(schemaTotal)});
        schemaItem->setIcon(0, quesail::ui::objectIcon(QStringLiteral("schema")));
        schemaItem->setData(0, Qt::UserRole, schemaFilter);
        schemaItem->setData(0, Qt::UserRole + 1, QString{});
        schemaItem->setData(0, Qt::UserRole + 2, 0);

        for (int s = 1; s <= 7; ++s) {
            const auto stIt = scIt.value().constFind(s);
            if (stIt == scIt.value().cend() || stIt.value().isEmpty())
                continue;
            int stageTotal = 0;
            for (const int cnt : stIt.value())
                stageTotal += cnt;
            const auto stageEnum = static_cast<quesail::MigrationStage>(s);
            auto *stageItem = new QTreeWidgetItem(
                schemaItem, {QStringLiteral("%1 (%2)")
                                 .arg(quesail::migrationStageLabel(stageEnum))
                                 .arg(stageTotal)});
            const auto firstKind = stIt.value().cbegin().key();
            stageItem->setIcon(0, quesail::ui::objectIcon(objectIconKeyForKind(firstKind)));
            stageItem->setData(0, Qt::UserRole, schemaFilter);
            stageItem->setData(0, Qt::UserRole + 1, QString{});
            stageItem->setData(0, Qt::UserRole + 2, s);

            for (auto kindIt = stIt.value().cbegin(); kindIt != stIt.value().cend(); ++kindIt) {
                const QString kindKey = quesail::migrationObjectKindKey(kindIt.key());
                auto *kindItem = new QTreeWidgetItem(
                    stageItem, {QStringLiteral("%1 (%2)")
                                    .arg(quesail::migrationObjectKindLabel(kindIt.key()))
                                    .arg(kindIt.value())});
                kindItem->setIcon(0, quesail::ui::objectIcon(objectIconKeyForKind(kindIt.key())));
                kindItem->setData(0, Qt::UserRole, schemaFilter);
                kindItem->setData(0, Qt::UserRole + 1, kindKey);
                kindItem->setData(0, Qt::UserRole + 2, s);
            }
        }
    }
    objectTree_->expandAll();
    objectTree_->setCurrentItem(rootItem);
}

void DataTransferPane::applyObjectFilters() {
    objectModel_->setFilters(activeTreeKindFilter_, activeTreeSchemaFilter_, objectSearchInput_->text(),
                             false, {}, activeTreeStageFilter_, quesail::ui::onlyShowMatchesFor(objectSearchInput_));
    updatePage2SummaryBadges();
    updateActionStates();
}

void DataTransferPane::onObjectTreeClicked(QTreeWidgetItem *item) {
    if (!item)
        return;
    activeTreeSchemaFilter_ = item->data(0, Qt::UserRole).toString();
    activeTreeKindFilter_ = item->data(0, Qt::UserRole + 1).toString();
    activeTreeStageFilter_ = item->data(0, Qt::UserRole + 2).toInt();
    applyObjectFilters();
}

void DataTransferPane::onSelectionModeChanged() {
    currentPlan_.selectionMode = static_cast<quesail::ObjectSelectionMode>(selectionModeSelect_->currentData().toInt());
    updateActionStates();
}

void DataTransferPane::onConflictPolicyChanged() {
    currentPlan_.objectConflict = static_cast<quesail::ObjectConflictPolicy>(objectConflictSelect_->currentData().toInt());
    currentPlan_.dataConflict = static_cast<quesail::DataConflictPolicy>(dataConflictSelect_->currentData().toInt());
    if (lastSourceProfile_ && lastTargetProfile_) {
        for (auto &obj : currentPlan_.objects) {
            if (obj.kind == quesail::MigrationObjectKind::Table) {
                const auto preview = quesail::buildTableDataSqlPreview(
                    *lastSourceProfile_, *lastTargetProfile_, obj, currentPlan_.dataConflict);
                obj.previewSelectSql = preview.first;
                obj.previewInsertSql = preview.second;
            }
        }
    }
    refreshSqlAndDiffPreview();
}

void DataTransferPane::applyLengthPolicyToPlan() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const quesail::ColumnLengthPolicy policy = currentLengthPolicyFromUi();
    const quesail::IdentifierCasePolicy casePolicy = currentIdentifierCasePolicyFromUi();
    const bool caseSensitive = currentCaseSensitiveMatchingFromUi();
    const bool emulateSeq = currentEmulateSequencesFromUi();

    currentPlan_.identifierCasePolicy = casePolicy;
    currentPlan_.caseSensitiveMatching = caseSensitive;
    currentPlan_.emulateSequencesWithTable = emulateSeq;
    currentTask_.lengthPolicy = policy;
    currentTask_.options.lengthPolicy = policy;
    currentTask_.options.identifierCasePolicy = casePolicy;
    currentTask_.options.caseSensitiveMatching = caseSensitive;
    currentTask_.options.emulateSequencesWithTable = emulateSeq;

    if (currentPlan_.objects.isEmpty())
        return;

    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    if (!dstOpt)
        return;
    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const quesail::ConnectionProfile effectiveSrc = srcOpt ? *srcOpt : quesail::ConnectionProfile{};

    quesail::reapplyColumnLengthPolicy(*dstOpt, currentPlan_, policy);
    quesail::applyIdentifierCaseAndSchemaPolicy(effectiveSrc, *dstOpt, currentPlan_, casePolicy, caseSensitive);

    if (srcOpt) {
        for (auto &obj : currentPlan_.objects) {
            if (obj.kind == quesail::MigrationObjectKind::Table) {
                const auto preview = quesail::buildTableDataSqlPreview(
                    *srcOpt, *dstOpt, obj, currentPlan_.dataConflict);
                obj.previewSelectSql = preview.first;
                obj.previewInsertSql = preview.second;
            }
        }
    }

    objectModel_->setPlan(&currentPlan_);
    applyObjectFilters();
    refreshPreviewObjectList();
    refreshSqlAndDiffPreview();
    refreshRemigrateTableSelector();
    updateActionStates();
}

void DataTransferPane::selectAllVisibleObjects(bool checked) {
    objectModel_->setAllVisibleChecked(checked);
    updatePage2SummaryBadges();
    refreshPreviewObjectList();
    refreshRemigrateTableSelector();
    updateActionStates();
}

void DataTransferPane::planObjectsAsync(bool advanceToPreview) {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto srcProfile = authenticateEndpointProfile(Side::Source);
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateEndpointProfile(Side::Target);
    if (!dstProfile)
        return;

    const QStringList srcSchemas = selectedSourceSchemas();
    const QString dstSchema = selectedTargetSchema();
    const auto selMode = static_cast<quesail::ObjectSelectionMode>(selectionModeSelect_->currentData().toInt());
    const auto objConflict = static_cast<quesail::ObjectConflictPolicy>(objectConflictSelect_->currentData().toInt());
    const auto dataConflict = static_cast<quesail::DataConflictPolicy>(dataConflictSelect_->currentData().toInt());

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    struct Outcome {
        quesail::MigrationTaskPlan plan;
        QString error;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([src = *srcProfile, srcSchemas, dst = *dstProfile, dstSchema,
                                    selMode, objConflict, dataConflict, cancel, out] {
        try {
            out->plan = quesail::planMigrationTask(
                src, srcSchemas, dst, dstSchema, selMode, objConflict, dataConflict, cancel);
        } catch (const std::exception &e) {
            out->error = QString::fromUtf8(e.what());
        } catch (...) {
            out->error = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, advanceToPreview,
                                               src = *srcProfile, dst = *dstProfile] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        if (!out->error.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("扫描迁移对象失败"), out->error);
            updateActionStates();
            return;
        }
        if (out->plan.cancelled) {
            updateActionStates();
            return;
        }

        clearAiSuggestions();
        currentPlan_ = std::move(out->plan);
        if (!currentTask_.taskId.trimmed().isEmpty())
            currentPlan_.taskId = currentTask_.taskId;
        lastSourceProfile_ = src;
        lastTargetProfile_ = dst;
        const quesail::ColumnLengthPolicy policy = currentLengthPolicyFromUi();
        if (policy.charLengthMultiplier != 1.0 || !policy.promoteOverLimitToText || policy.widenCharToVarchar)
            quesail::reapplyColumnLengthPolicy(dst, currentPlan_, policy);
        const quesail::IdentifierCasePolicy casePolicy = currentIdentifierCasePolicyFromUi();
        const bool caseSensitive = currentCaseSensitiveMatchingFromUi();
        currentPlan_.emulateSequencesWithTable = currentEmulateSequencesFromUi();
        quesail::applyIdentifierCaseAndSchemaPolicy(src, dst, currentPlan_, casePolicy, caseSensitive);

        // Phase 3: Mount & pre-apply verified L4 dialect KB rules only when AI assist is enabled
        if (isAiAssistEnabled()) {
            quesail::loadMigrationKnowledgeBase(workspaceDataDirectory(), knowledgeBase_);
            quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
            const auto l4Res = quesail::applyKnowledgeBaseToMigrationPlan(
                currentPlan_, currentMemory_, knowledgeBase_, src.driver, dst.driver, taskDirectory());
            if (copilotPanel_) {
                copilotPanel_->setKnowledgeBase(knowledgeBase_);
                copilotPanel_->setMemory(currentMemory_);
                if (l4Res.objectsUpdated > 0)
                    copilotPanel_->appendActivityLine(quesail::trText(QStringLiteral("新任务规划自动命中 L4 跨任务方言知识库，已在零重试前预优化 %1 个对象 DDL（应用 %2 条规则）")).arg(l4Res.objectsUpdated).arg(l4Res.rulesAppliedCount));
            }
        }
        for (auto &obj : currentPlan_.objects) {
            if (obj.kind == quesail::MigrationObjectKind::Table) {
                const auto preview = quesail::buildTableDataSqlPreview(
                    src, dst, obj, currentPlan_.dataConflict);
                obj.previewSelectSql = preview.first;
                obj.previewInsertSql = preview.second;
            }
        }
        activeTreeKindFilter_.clear();
        activeTreeSchemaFilter_.clear();
        activeTreeStageFilter_ = 0;
        objectModel_->setPlan(&currentPlan_);
        rebuildObjectTree();
        applyObjectFilters();
        if (objectModel_->rowCount() > 0) {
            objectTableView_->selectRow(0);
            onSelectedObjectChanged();
        }
        refreshPreviewObjectList();
        refreshRemigrateTableSelector();
        updateActionStates();
        if (advanceToPreview)
            setCurrentPageIndex(PageSqlPreviewAi);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::onSelectedObjectChanged() {
    const auto idx = objectTableView_->currentIndex();
    const auto *obj = idx.isValid() ? objectModel_->objectAtVisibleRow(idx.row()) : nullptr;
    const bool isSubObj = idx.isValid() && objectModel_->subObjectAtVisibleRow(idx.row()) != nullptr;
    const bool isTable = obj && obj->kind == quesail::MigrationObjectKind::Table && !isSubObj;
    const bool canEdit = isTable && !busy_ && !externalBusy_ && !isTaskArchived();
    tableWhereInput_->setEnabled(canEdit);
    splitColumnInput_->setEnabled(canEdit);
    splitStartInput_->setEnabled(canEdit);
    splitEndInput_->setEnabled(canEdit);
    splitChunksInput_->setEnabled(canEdit);
    applyTableFilterButton_->setEnabled(canEdit);

    if (isTable) {
        tableWhereInput_->setText(obj->whereFilter);
        splitColumnInput_->setText(obj->splitColumn);
        splitStartInput_->setText(obj->splitRangeStart);
        splitEndInput_->setText(obj->splitRangeEnd);
        splitChunksInput_->setValue(qBound(1, obj->splitChunkCount, 256));
    } else {
        tableWhereInput_->clear();
        splitColumnInput_->clear();
        splitStartInput_->clear();
        splitEndInput_->clear();
        splitChunksInput_->setValue(1);
    }
}

void DataTransferPane::applySelectedTableFilterConfig() {
    if (isTaskArchived())
        return;
    const auto idx = objectTableView_->currentIndex();
    auto *obj = idx.isValid() ? objectModel_->objectAtVisibleRow(idx.row()) : nullptr;
    if (!obj || obj->kind != quesail::MigrationObjectKind::Table ||
        objectModel_->subObjectAtVisibleRow(idx.row()) != nullptr) {
        return;
    }

    obj->whereFilter = tableWhereInput_->text().trimmed();
    obj->splitColumn = splitColumnInput_->text().trimmed();
    obj->splitRangeStart = splitStartInput_->text().trimmed();
    obj->splitRangeEnd = splitEndInput_->text().trimmed();
    obj->splitChunkCount = splitChunksInput_->value();

    if (lastSourceProfile_ && lastTargetProfile_) {
        const auto preview = quesail::buildTableDataSqlPreview(
            *lastSourceProfile_, *lastTargetProfile_, *obj, currentPlan_.dataConflict);
        obj->previewSelectSql = preview.first;
        obj->previewInsertSql = preview.second;
    }

    objectModel_->refreshObjectByKey(obj->objectKey);
    const QString dataKey = makeTableDataObjectKey(obj->schema, obj->name);
    objectModel_->refreshObjectByKey(dataKey);
    if (obj->objectKey == activePreviewObjectKey_ || dataKey == activePreviewObjectKey_)
        refreshSqlAndDiffPreview();
}

void DataTransferPane::updatePage2SummaryBadges() {
    const int selected = objectModel_->selectedCount();
    const qint64 bytes = objectModel_->selectedBytes();
    const qint64 rows = objectModel_->selectedRows();
    applyBadgeStyle(page2SelectedBadge_,
                    quesail::trText(QStringLiteral("已选 %1 / %2 个对象 (%3 行)"))
                        .arg(selected)
                        .arg(currentPlan_.objects.size())
                        .arg(rows),
                    selected > 0 ? QStringLiteral("dev") : QStringLiteral("neutral"));

    applyBadgeStyle(page2SizeBadge_,
                    quesail::trText(QStringLiteral("预计数据量：%1")).arg(quesail::formatMigrationBytes(bytes)),
                    QStringLiteral("neutral"));
    if (currentStrategy_.estimatedMaxSeconds > 0) {
        applyBadgeStyle(page2EstimateBadge_,
                        quesail::trText(QStringLiteral("预估耗时：%1 ~ %2 秒"))
                            .arg(currentStrategy_.estimatedMinSeconds)
                            .arg(currentStrategy_.estimatedMaxSeconds),
                        QStringLiteral("neutral"));
    } else {
        applyBadgeStyle(page2EstimateBadge_, QStringLiteral("预估耗时：待评估"), QStringLiteral("neutral"));
    }
}

// ============================================================================
// Page 3 Actions: Dual SqlEditor DDL Diff, Online Edit, SQL Preview, AI
// ============================================================================

void DataTransferPane::syncCopilotSummary() {
    if (!copilotPanel_)
        return;
    int unresolved = 0;
    for (const auto &e : lastReport_.errors) {
        if (!e.resolvedManually)
            ++unresolved;
    }
    const auto clusters = quesail::clusterMigrationErrors(lastReport_.errors, &currentPlan_);
    copilotPanel_->setErrorSummary(unresolved, clusters.size());
    copilotPanel_->setMemory(currentMemory_);
}

void DataTransferPane::askCopilotQuestionAsync(const QString &question) {
    if (!isAiAssistEnabled() || busy_ || externalBusy_ || question.trimmed().isEmpty())
        return;

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);

    static const QStringList stageNames = {
        QStringLiteral("S1-S3 连接与评估"),
        QStringLiteral("S4 对象与策略"),
        QStringLiteral("S4 SQL 预览与 AI"),
        QStringLiteral("S5-S6 执行监控"),
        QStringLiteral("S7-S8 结果与待处理")
    };
    const QString stage = stageNames.value(currentPageIndex(), QStringLiteral("通用"));
    const QString activeKey = activePreviewObjectKey_;
    const QString dir = taskDirectory();
    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto planCopy = currentPlan_;
    auto reportCopy = lastReport_;
    QPointer<DataTransferPane> guarded(this);

    setTaskBusy(true);
    auto *thread = QThread::create([memPtr, dir, planCopy, reportCopy, stage, activeKey, question, remoteReq] {
        quesail::ui::safeRunWorker("data-transfer-ai", [&] {
            quesail::MigrationLlmInvoker invoker;
            if (remoteReq)
                invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
            quesail::answerMigrationTaskQuestion(
                *memPtr, dir, planCopy, &reportCopy, stage, activeKey, question, invoker);
        }, [](const QString &) {});
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, memPtr] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeThread_.clear();
        currentMemory_ = *memPtr;
        if (copilotPanel_)
            copilotPanel_->setMemory(currentMemory_);
        lastAiAssessAdvice_.reset();
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::runAiAssessmentAnalysisAsync() {
    if (!isAiAssistEnabled() || busy_ || externalBusy_ || isTaskArchived())
        return;
    if (currentPortrait_.databaseKind == quesail::DatabaseKind::Unknown && currentPreChecks_.isEmpty()) {
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("尚无画像或预检数据"),
            QStringLiteral("请先点击「采集源库画像」或「执行迁移前检查」，再使用 AI 深度评估与预检解读。"));
        return;
    }

    if (copilotPanel_ && !copilotPanel_->isVisible()) {
        copilotPanel_->show();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(true);
        }
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    const QString dir = taskDirectory();
    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto srcPortrait = currentPortrait_;
    auto tgtPortrait = currentTargetPortrait_;
    if (tgtPortrait.databaseKind == quesail::DatabaseKind::Unknown) {
        if (const auto dst = findProfile(currentProfileId(Side::Target)))
            tgtPortrait.databaseKind = dst->driver;
    }
    auto checks = currentPreChecks_;
    auto lenPol = currentLengthPolicyFromUi();
    auto execOpts = buildExecutionOptionsFromUi();
    auto advicePtr = std::make_shared<quesail::MigrationAssessmentAiAdvice>();
    QPointer<DataTransferPane> guarded(this);

    setTaskBusy(true);
    auto *thread = QThread::create([memPtr, dir, srcPortrait, tgtPortrait, checks, lenPol, execOpts, remoteReq, advicePtr] {
        quesail::ui::safeRunWorker(
            "data-transfer-ai",
            [&] {
                quesail::MigrationLlmInvoker invoker;
                if (remoteReq)
                    invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
                *advicePtr = quesail::analyzeMigrationAssessmentWithAi(
                    *memPtr, dir, srcPortrait, tgtPortrait, checks, lenPol, execOpts, invoker);
            },
            [advicePtr](const QString &err) { advicePtr->riskSummary = err; });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, memPtr, advicePtr] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeThread_.clear();
        currentMemory_ = *memPtr;
        lastAiAssessAdvice_ = *advicePtr;

        QStringList blocks;
        blocks << QStringLiteral("=== AI 深度评估与预检解读 ===");
        blocks << advicePtr->riskSummary;
        if (!advicePtr->highRiskHighlights.isEmpty()) {
            blocks << QStringLiteral("\n[关键风险提示]");
            for (const QString &h : advicePtr->highRiskHighlights)
                blocks << QStringLiteral("• ") + h;
        }
        if (!advicePtr->preCheckFixCommands.isEmpty()) {
            blocks << QStringLiteral("\n[建议修复 SQL / 操作]");
            for (const QString &cmd : advicePtr->preCheckFixCommands)
                blocks << cmd;
        }
        blocks << quesail::trText(QStringLiteral("\n[建议迁移策略补丁] %1")).arg(advicePtr->strategyPatch.rationale);
        const QString formatted = blocks.join(QLatin1Char('\n'));

        if (strategyText_) {
            const QString existing = strategyText_->toPlainText().trimmed();
            strategyText_->setPlainText(existing.isEmpty() ? formatted : (existing + QStringLiteral("\n\n") + formatted));
        }
        if (copilotPanel_) {
            copilotPanel_->setMemory(currentMemory_);
            copilotPanel_->appendActivityLine(quesail::trText(QStringLiteral("AI 评估解读完成：%1")).arg(advicePtr->riskSummary));
        }
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::applyLastAiStrategyPatch() {
    if (!isAiAssistEnabled() || busy_ || externalBusy_ || isTaskArchived() || !lastAiAssessAdvice_.has_value())
        return;

    quesail::ColumnLengthPolicy lenPol = currentLengthPolicyFromUi();
    quesail::MigrationExecutionOptions opts = buildExecutionOptionsFromUi();
    quesail::applyMigrationStrategyPatch(
        lenPol, opts, currentMemory_, taskDirectory(),
        lastAiAssessAdvice_->strategyPatch, lastAiAssessAdvice_->suggestedDecisions);

    if (lengthMultiplierSelect_) {
        QSignalBlocker b(lengthMultiplierSelect_);
        int bestIdx = 0;
        double bestDiff = 999.0;
        for (int i = 0; i < lengthMultiplierSelect_->count(); ++i) {
            const double diff = std::abs(lengthMultiplierSelect_->itemData(i).toDouble() - lenPol.charLengthMultiplier);
            if (diff < bestDiff) {
                bestDiff = diff;
                bestIdx = i;
            }
        }
        lengthMultiplierSelect_->setCurrentIndex(bestIdx);
    }
    if (promoteOverLimitCheck_)
        promoteOverLimitCheck_->setChecked(lenPol.promoteOverLimitToText);
    if (widenCharToVarcharCheck_)
        widenCharToVarcharCheck_->setChecked(lenPol.widenCharToVarchar);
    if (workerThreadsInput_)
        workerThreadsInput_->setValue(qBound(1, opts.workerThreads, 16));
    if (batchSizeInput_)
        batchSizeInput_->setValue(qBound(100, opts.batchSize, 50000));
    if (splitConstraintsCheck_)
        splitConstraintsCheck_->setChecked(opts.splitTableConstraints);
    if (disableTriggersCheck_)
        disableTriggersCheck_->setChecked(opts.disableTriggersDuringDataLoad);

    currentTask_.lengthPolicy = lenPol;
    currentTask_.options = opts;
    if (!currentPlan_.objects.isEmpty())
        applyLengthPolicyToPlan();
    syncCurrentTaskSnapshot();
    persistCurrentTask();
    if (copilotPanel_) {
        copilotPanel_->setMemory(currentMemory_);
        copilotPanel_->appendActivityLine(
            quesail::trText(QStringLiteral("已一键应用 AI 推荐策略并写入 L1 记忆（长度倍率 %1x，线程数 %2，批次 %3）"))
                .arg(lenPol.charLengthMultiplier, 0, 'f', 1)
                .arg(opts.workerThreads)
                .arg(opts.batchSize));
    }
    updateActionStates();
}

void DataTransferPane::runAiVerificationAttributionAsync() {
    if (!isAiAssistEnabled() || busy_ || externalBusy_)
        return;

    if (copilotPanel_ && !copilotPanel_->isVisible()) {
        copilotPanel_->show();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(true);
        }
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    const QString dir = taskDirectory();
    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto planCopy = currentPlan_;
    auto verCopy = lastReport_.verification;
    auto outPtr = std::make_shared<quesail::MigrationVerificationAiAnalysis>();
    QPointer<DataTransferPane> guarded(this);

    setTaskBusy(true);
    auto *thread = QThread::create([memPtr, dir, planCopy, verCopy, remoteReq, outPtr] {
        quesail::ui::safeRunWorker(
            "data-transfer-ai",
            [&] {
                quesail::MigrationLlmInvoker invoker;
                if (remoteReq)
                    invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
                *outPtr = quesail::analyzeMigrationVerificationDiffsWithAi(*memPtr, dir, planCopy, verCopy, invoker);
            },
            [outPtr](const QString &err) { outPtr->summary = err; });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, memPtr, outPtr] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeThread_.clear();
        currentMemory_ = *memPtr;

        QStringList lines;
        lines << QStringLiteral("=== AI 迁移后校验差异归因结果 ===");
        lines << outPtr->summary;
        if (!outPtr->attributions.isEmpty()) {
            lines << QStringLiteral("\n[逐列差异分类与核对 SQL]");
            const int cap = qMin(40, static_cast<int>(outPtr->attributions.size()));
            for (int i = 0; i < cap; ++i) {
                const auto &a = outPtr->attributions.at(i);
                lines << QStringLiteral("%1. [%2.%3 | %4] (%5 · %6)")
                             .arg(i + 1)
                             .arg(a.tableName, a.columnName, a.pkCondition,
                                  a.isFalsePositive ? QStringLiteral("假阳性") : QStringLiteral("真实差异"),
                                  a.classification);
                lines << quesail::trText(QStringLiteral("   说明：%1")).arg(a.explanation);
                lines << quesail::trText(QStringLiteral("   源库核对 SQL：%1")).arg(a.sourceLookupSql);
                lines << quesail::trText(QStringLiteral("   目标核对 SQL：%1")).arg(a.targetLookupSql);
            }
        }
        if (!outPtr->postMigrationActions.isEmpty()) {
            lines << QStringLiteral("\n[后续处理建议]");
            for (const QString &act : outPtr->postMigrationActions)
                lines << QStringLiteral("• ") + act;
        }
        if (verifySampleDetailView_)
            verifySampleDetailView_->setPlainText(lines.join(QLatin1Char('\n')));
        if (verifySubTabs_ && verifySampleTable_)
            verifySubTabs_->setCurrentIndex(3);
        if (copilotPanel_) {
            copilotPanel_->setMemory(currentMemory_);
            copilotPanel_->appendActivityLine(quesail::trText(QStringLiteral("S7 差异归因完成：%1")).arg(outPtr->summary));
        }
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::ensureOfflineAiSummaryOnReport() {
    if (!isAiAssistEnabled() || !lastReport_.aiHealthSummary.trimmed().isEmpty() || lastReport_.objects.isEmpty())
        return;
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    const auto analysis = quesail::analyzeMigrationReport(lastReport_);
    const auto summary = quesail::generateMigrationReportAiSummary(
        currentMemory_, taskDirectory(), lastReport_, analysis, {});
    quesail::attachAiSummaryToReport(lastReport_, summary);
    if (reportDashboard_)
        reportDashboard_->setReport(lastReport_);
}

void DataTransferPane::generateAiReportSummaryAsync() {
    if (!isAiAssistEnabled() || busy_ || externalBusy_ || lastReport_.objects.isEmpty())
        return;

    if (copilotPanel_ && !copilotPanel_->isVisible()) {
        copilotPanel_->show();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(true);
        }
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    const QString dir = taskDirectory();
    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto repCopy = lastReport_;
    auto analysisCopy = quesail::analyzeMigrationReport(lastReport_);
    auto sumPtr = std::make_shared<quesail::MigrationReportAiSummary>();
    QPointer<DataTransferPane> guarded(this);

    setTaskBusy(true);
    auto *thread = QThread::create([memPtr, dir, repCopy, analysisCopy, remoteReq, sumPtr] {
        quesail::ui::safeRunWorker("data-transfer-ai", [&] {
            quesail::MigrationLlmInvoker invoker;
            if (remoteReq)
                invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
            *sumPtr = quesail::generateMigrationReportAiSummary(*memPtr, dir, repCopy, analysisCopy, invoker);
        }, [](const QString &) {});
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, memPtr, sumPtr] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeThread_.clear();
        currentMemory_ = *memPtr;
        quesail::attachAiSummaryToReport(lastReport_, *sumPtr);
        if (reportDashboard_)
            reportDashboard_->setReport(lastReport_);
        if (resultSubTabs_ && reportDashboard_)
            resultSubTabs_->setCurrentWidget(reportDashboard_);
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        if (copilotPanel_) {
            copilotPanel_->setMemory(currentMemory_);
            copilotPanel_->appendActivityLine(QStringLiteral("已生成 S8 AI 报告总结并嵌入 HTML/PDF/Word 报告。"));
        }
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::runAiBatchAutoHealAsync(bool automaticAfterMigration) {
    if (!isAiAssistEnabled() || busy_ || externalBusy_ || isTaskArchived())
        return;

    QVector<quesail::MigrationErrorRecord> unresolved;
    for (const auto &e : lastReport_.errors) {
        if (!e.resolvedManually)
            unresolved.push_back(e);
    }
    if (unresolved.isEmpty())
        return;

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = authenticateEndpointProfile(Side::Target);
    if (!dstOpt)
        return;
    if (dstOpt->readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("目标库只读"), QStringLiteral("目标连接处于只读模式，无法执行自动修复重试"));
        return;
    }

    if (copilotPanel_ && !copilotPanel_->isVisible()) {
        copilotPanel_->show();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(true);
        }
    }
    if (copilotPanel_) {
        copilotPanel_->appendActivityLine(
            automaticAfterMigration
                ? quesail::trText(QStringLiteral("检测到 %1 项待处理错误，已触发 L2 受控自动修复")).arg(unresolved.size())
                : QStringLiteral("正在执行 AI 批量错误聚类与受控自动修复"));
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    const auto conflict = static_cast<quesail::ObjectConflictPolicy>(objectConflictSelect_->currentData().toInt());
    const QString targetSchema = selectedTargetSchema();
    const QString dir = taskDirectory();
    const auto srcKind = srcOpt ? srcOpt->driver : currentTask_.sourceDriver;
    const QString srcVer = !currentPortrait_.version.isEmpty() ? currentPortrait_.version : lastReport_.sourceVersion;
    const auto dstKind = dstOpt->driver;
    const QString dstVer = lastReport_.targetVersion;

    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto planPtr = std::make_shared<quesail::MigrationTaskPlan>(buildTaskSnapshotFromUi());
    auto kbCopy = knowledgeBase_;
    quesail::MultiAgentRepairOptions maOpts;
    maOpts.maxParallelAgents = copilotPanel_ ? copilotPanel_->parallelAgentCount() : 3;
    maOpts.enableAdversarialCritic = !copilotPanel_ || copilotPanel_->adversarialCriticEnabled();
    maOpts.maxAdversarialRounds = qBound(1, currentMemory_.maxAutoRetryRounds, 3);
    auto maSummaryPtr = std::make_shared<quesail::MultiAgentRepairSummary>();
    auto healedResultsPtr = std::make_shared<QHash<QString, QString>>();
    auto resultsMutex = std::make_shared<QMutex>();
    QPointer<DataTransferPane> guarded(this);

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    auto *thread = QThread::create([guarded, memPtr, dir, planPtr, kbCopy, maOpts, srcKind, srcVer,
                                    dstProfile = *dstOpt, dstKind, dstVer, targetSchema,
                                    conflict, unresolved, remoteReq, maSummaryPtr, healedResultsPtr, resultsMutex, cancel] {
        quesail::ui::safeRunWorker("data-transfer-heal", [&] {
            quesail::MigrationLlmInvoker invoker;
            quesail::MigrationToolLlmInvoker toolInvoker;
            if (remoteReq) {
                invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
                toolInvoker = quesail::makeBlockingRemoteToolAiInvoker(*remoteReq, 45000);
            }

            auto executor = [dstProfile, targetSchema, conflict, cancel, healedResultsPtr, resultsMutex](
                                const QString &objKey, const QString &ddl,
                                quesail::MigrationObjectKind kind, const QString &targetName) {
                const auto execRes = quesail::executeSingleObjectDdl(
                    dstProfile, targetSchema, ddl, kind, targetName, conflict, cancel);
                if (execRes.ok) {
                    QMutexLocker lk(resultsMutex.get());
                    healedResultsPtr->insert(objKey, ddl);
                }
                return execRes;
            };

            auto progressCb = [guarded](const quesail::MigrationAutoHealEvent &ev) {
                quesail::ui::postToGui(guarded, [guarded, ev] {
                    if (!guarded->copilotPanel_)
                        return;
                    guarded->copilotPanel_->appendActivityLine(
                        QStringLiteral("[%1] %2: %3").arg(ev.status, ev.objectKey, ev.detail));
                });
            };

            *maSummaryPtr = quesail::runMultiAgentParallelRepair(
                *memPtr, dir, *planPtr, srcKind, srcVer, dstKind, dstVer,
                unresolved, executor, maOpts, invoker, toolInvoker, &kbCopy, progressCb, cancel);
        }, [](const QString &) {});
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, memPtr, planPtr, maSummaryPtr, healedResultsPtr] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        currentMemory_ = *memPtr;
        currentPlan_ = std::move(*planPtr);
        const auto &healSum = maSummaryPtr->healSummary;

        const QSet<QString> healedKeys = QSet<QString>(
            healSum.healedObjectKeys.cbegin(), healSum.healedObjectKeys.cend());
        for (auto &repObj : lastReport_.objects) {
            if (healedKeys.contains(repObj.objectKey)) {
                repObj.status = QStringLiteral("success");
                repObj.schemaApplied = true;
                repObj.errorSummary = maSummaryPtr->aiStatusByObjectKey.value(
                    repObj.objectKey, QStringLiteral("AI 已自动修复并编译通过"));
                if (healedResultsPtr->contains(repObj.objectKey))
                    repObj.targetDdl = healedResultsPtr->value(repObj.objectKey);
            } else {
                if (maSummaryPtr->bestCandidateDdls.contains(repObj.objectKey))
                    repObj.targetDdl = maSummaryPtr->bestCandidateDdls.value(repObj.objectKey);
                if (maSummaryPtr->aiStatusByObjectKey.contains(repObj.objectKey)) {
                    const QString st = maSummaryPtr->aiStatusByObjectKey.value(repObj.objectKey);
                    if (!repObj.errorSummary.contains(st)) {
                        repObj.errorSummary = repObj.errorSummary.trimmed().isEmpty()
                                                  ? st
                                                  : QStringLiteral("[%1]\n%2").arg(st, repObj.errorSummary);
                    }
                }
            }
        }
        QVector<quesail::MigrationErrorRecord> remaining;
        lastReport_.errorCategoryCounts.clear();
        for (auto e : lastReport_.errors) {
            if (healedKeys.contains(e.objectKey))
                continue;
            if (maSummaryPtr->bestCandidateDdls.contains(e.objectKey)) {
                const QString bestDdl = maSummaryPtr->bestCandidateDdls.value(e.objectKey);
                if (!bestDdl.trimmed().isEmpty()) {
                    e.failedSql = bestDdl;
                    if (auto *planObj = findObjectPlanMutable(currentPlan_, e.objectKey);
                        planObj && !planObj->manuallyEdited) {
                        planObj->convertedDdl = bestDdl;
                        planObj->aiPreConverted = true;
                    } else if (auto *planSub = findSubObjectPlanMutable(currentPlan_, e.objectKey, nullptr);
                               planSub && !planSub->manuallyEdited) {
                        planSub->convertedDdl = bestDdl;
                    }
                }
            }
            if (maSummaryPtr->aiStatusByObjectKey.contains(e.objectKey)) {
                const QString st = maSummaryPtr->aiStatusByObjectKey.value(e.objectKey);
                if (!e.suggestedAction.contains(st))
                    e.suggestedAction = QStringLiteral("[%1] %2").arg(st, e.suggestedAction);
            }
            remaining.push_back(std::move(e));
            if (!remaining.back().resolvedManually) {
                lastReport_.errorCategoryCounts[remaining.back().category] =
                    lastReport_.errorCategoryCounts.value(remaining.back().category, 0) + 1;
            }
        }
        lastReport_.errors = std::move(remaining);
        if (lastReport_.errors.isEmpty() && !lastReport_.paused)
            currentTask_.status = quesail::MigrationTaskStatus::Completed;

        appendTaskLog(QStringLiteral("S4"), QStringLiteral("INFO"), currentTask_.taskId,
                      quesail::trText(QStringLiteral("多 Agent 协作修复完成：共 %1 波次（峰值并发 %2），成功自愈 %3 项"
                                     "（规则批量 %4 · 依赖零成本回放 %5 · 对抗精修 %6 · ReAct 工具 %7 步 · 模型调用 %8 次），待人工 %9 项"))
                          .arg(maSummaryPtr->wavesExecuted)
                          .arg(maSummaryPtr->peakParallelWorkers)
                          .arg(healSum.autoHealedCount)
                          .arg(healSum.batchRuleHealedCount)
                          .arg(maSummaryPtr->dependencyReplayedCount)
                          .arg(maSummaryPtr->adversarialRefinedCount)
                          .arg(maSummaryPtr->reactToolStepsTotal)
                          .arg(healSum.llmCallsMade)
                          .arg(healSum.manualQueueCount));

        populateResultViews(lastReport_, false);
        objectModel_->setPlan(&currentPlan_);
        refreshPreviewObjectList();
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::runAdversarialRefineForActiveObjectAsync() {
    if (!isAiAssistEnabled() || busy_ || externalBusy_ || isTaskArchived() || activePreviewObjectKey_.trimmed().isEmpty())
        return;

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = authenticateEndpointProfile(Side::Target);
    if (!srcOpt || !dstOpt)
        return;

    if (!aiPanel_->isVisible()) {
        aiPanel_->setVisible(true);
        if (toggleAiPanelButton_)
            toggleAiPanelButton_->setText(QStringLiteral("折叠 AI 面板"));
    }
    if (copilotPanel_ && !copilotPanel_->isVisible()) {
        copilotPanel_->show();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(true);
        }
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    const QString objKey = activePreviewObjectKey_;
    const QString dir = taskDirectory();
    const QString targetSchema = selectedTargetSchema();
    const auto conflict = static_cast<quesail::ObjectConflictPolicy>(objectConflictSelect_->currentData().toInt());
    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto planCopy = buildTaskSnapshotFromUi();
    auto kbCopy = knowledgeBase_;
    auto outPtr = std::make_shared<quesail::AdversarialRefinementResult>();
    const int maxAdvRounds = qBound(1, currentMemory_.maxAutoRetryRounds, 3);
    const QString srcVer = !currentPortrait_.version.isEmpty() ? currentPortrait_.version : lastReport_.sourceVersion;
    const QString dstVer = lastReport_.targetVersion;
    QPointer<DataTransferPane> guarded(this);

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    auto *thread = QThread::create([memPtr, planCopy, objKey, srcOpt = *srcOpt, srcVer,
                                    dstOpt = *dstOpt, dstVer, targetSchema, conflict,
                                    kbCopy, remoteReq, maxAdvRounds, outPtr, cancel] {
        quesail::ui::safeRunWorker("data-transfer-ai", [&] {
            quesail::MigrationLlmInvoker convLlm;
            quesail::MigrationLlmInvoker criticLlm;
            quesail::MigrationToolLlmInvoker toolLlm;
            if (remoteReq) {
                convLlm = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
                criticLlm = convLlm;
                toolLlm = quesail::makeBlockingRemoteToolAiInvoker(*remoteReq, 45000);
            }
            auto liveExec = [dstOpt, targetSchema, conflict, cancel](
                                const QString &, const QString &ddl,
                                quesail::MigrationObjectKind kind, const QString &tName) {
                if (dstOpt.readOnly)
                    return quesail::SingleObjectExecutionResult{};
                return quesail::executeSingleObjectDdl(dstOpt, targetSchema, ddl, kind, tName, conflict, cancel);
            };
            quesail::MigrationObjectExecutor optExec;
            if (!dstOpt.readOnly)
                optExec = liveExec;

            *outPtr = quesail::runAdversarialPackageOrRoutineMigration(
                *memPtr, planCopy, objKey, srcOpt.driver, srcVer, dstOpt.driver, dstVer,
                nullptr, optExec, convLlm, criticLlm, toolLlm, &kbCopy, maxAdvRounds, cancel);
        }, [](const QString &) {});
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, memPtr, dir, objKey, outPtr] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        currentMemory_ = *memPtr;
        quesail::saveMigrationMemory(dir, currentMemory_);

        quesail::AiConversionSuggestion sug = outPtr->finalSuggestion;
        if (sug.convertedCode.trimmed().isEmpty())
            sug.convertedCode = outPtr->finalDdl;
        if (outPtr->approved)
            sug.confidence = QStringLiteral("高");

        if (!outPtr->rounds.isEmpty()) {
            const auto &lastRound = outPtr->rounds.last();
            sug.risks.prepend(quesail::trText(QStringLiteral("[对抗精修 %1 轮 · Critic 评分 %2/100] %3"))
                                  .arg(outPtr->roundsExecuted)
                                  .arg(lastRound.criticReview.semanticScore)
                                  .arg(lastRound.criticReview.summary));
        }
        finishAiSuggestion(objKey, sug, false, 0);

        if (copilotPanel_) {
            copilotPanel_->setMemory(currentMemory_);
            copilotPanel_->appendActivityLine(
                quesail::trText(QStringLiteral("AI 对抗精修 %1 完成（%2 轮 · %3 · ReAct 工具 %4 步）"))
                    .arg(objKey)
                    .arg(outPtr->roundsExecuted)
                    .arg(outPtr->approved ? QStringLiteral("Critic 审查通过") : QStringLiteral("建议人工复核"))
                    .arg(outPtr->reactToolSteps));
        }
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::runAiPreConvertManualObjectsAsync() {
    if (!isAiAssistEnabled() || busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = authenticateEndpointProfile(Side::Target);
    if (!srcOpt || !dstOpt)
        return;

    int manualCount = 0;
    for (const auto &obj : currentPlan_.objects) {
        if (obj.selected && !obj.manuallyEdited &&
            obj.conversionStatus == quesail::DdlConversionStatus::ManualRequired &&
            obj.disposition != quesail::ConversionDisposition::Skippable && obj.allowAiSuggestion) {
            ++manualCount;
        }
    }
    if (manualCount == 0) {
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("AI 预转换"), QStringLiteral("当前已选对象中没有待处理的高风险「必须人工处理」对象。"));
        return;
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    if (!remoteReq) {
        quesail::ui::MessageDialog::warning(
            this, QStringLiteral("未配置 AI 模型"), QStringLiteral("请先在设置中配置并启用远程 AI 模型，再执行批量预转换。"));
        return;
    }

    if (copilotPanel_ && !copilotPanel_->isVisible()) {
        copilotPanel_->show();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(true);
        }
    }
    if (copilotPanel_) {
        copilotPanel_->appendActivityLine(
            quesail::trText(QStringLiteral("正在对 %1 个高风险对象执行 AI 等价预转换（含 Converter + Critic 预检）")).arg(manualCount));
    }

    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto planPtr = std::make_shared<quesail::MigrationTaskPlan>(buildTaskSnapshotFromUi());
    auto kbCopy = knowledgeBase_;
    auto outPtr = std::make_shared<quesail::MigrationAiPreConvertSummary>();
    quesail::MultiAgentRepairOptions maOpts;
    maOpts.maxParallelAgents = copilotPanel_ ? copilotPanel_->parallelAgentCount() : 3;
    maOpts.enableAdversarialCritic = !copilotPanel_ || copilotPanel_->adversarialCriticEnabled();
    maOpts.maxAdversarialRounds = qBound(1, currentMemory_.maxAutoRetryRounds, 3);

    const QString srcVer = !currentPortrait_.version.isEmpty() ? currentPortrait_.version : lastReport_.sourceVersion;
    const QString dstVer = !currentTargetPortrait_.version.isEmpty() ? currentTargetPortrait_.version : lastReport_.targetVersion;
    const QString dir = taskDirectory();

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([guarded, memPtr, dir, planPtr, kbCopy, maOpts,
                                    srcProfile = *srcOpt, dstProfile = *dstOpt, srcVer, dstVer,
                                    remoteReq, outPtr, cancel] {
        quesail::ui::safeRunWorker("data-transfer-ai", [&] {
            const auto invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
            const auto toolInvoker = quesail::makeBlockingRemoteToolAiInvoker(*remoteReq, 45000);
            auto progressCb = [guarded](const quesail::MigrationAutoHealEvent &ev) {
                quesail::ui::postToGui(guarded, [guarded, ev] {
                    if (guarded->copilotPanel_) {
                        guarded->copilotPanel_->appendActivityLine(
                            QStringLiteral("[%1] %2: %3").arg(ev.status, ev.objectKey, ev.detail));
                    }
                });
            };
            *outPtr = quesail::preConvertManualObjectsWithAi(
                *memPtr, dir, *planPtr, srcProfile.driver, srcVer, dstProfile.driver, dstVer,
                maOpts, invoker, toolInvoker, &kbCopy, progressCb, cancel);
            quesail::applyIdentifierCaseAndSchemaPolicy(
                srcProfile, dstProfile, *planPtr, planPtr->identifierCasePolicy, planPtr->caseSensitiveMatching);
        }, [](const QString &) {});
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, memPtr, planPtr, outPtr] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        currentMemory_ = *memPtr;
        currentPlan_ = std::move(*planPtr);
        objectModel_->setPlan(&currentPlan_);
        rebuildObjectTree();
        applyObjectFilters();
        refreshPreviewObjectList();
        refreshSqlAndDiffPreview();
        saveCurrentTaskMemory();
        if (copilotPanel_) {
            copilotPanel_->setMemory(currentMemory_);
            copilotPanel_->appendActivityLine(
                quesail::trText(QStringLiteral("AI 预转换完成：已转警告放行 %1 项，保留草稿待微调 %2 项（调用模型 %3 次）"))
                    .arg(outPtr->preConvertedCount)
                    .arg(outPtr->draftOnlyCount)
                    .arg(outPtr->llmCallsMade));
        }
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}


#include "data_transfer_internal.hpp"
#include "quesail/migration_runtime.hpp"
#include "task_tracker.hpp"

using namespace quesail::desktop::data_transfer_detail;

DataTransferPane::DataTransferPane(
    const QVector<quesail::ConnectionProfile> *profiles,
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
    QString dataDirectory,
    QWidget *parent)
    : WorkspacePane(parent), profiles_(profiles), authenticate_(std::move(authenticate)),
      dataDirectory_(std::move(dataDirectory)) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("dataTransferPane")); quesail::installMigrationRuntimeHooks();
    savedTasks_ = quesail::listMigrationTasks(taskDirectory());
    currentTask_.taskId = generateUniqueTaskId(savedTasks_);
    currentTask_.title = quesail::generateUniqueMigrationTaskTitle(taskDirectory());
    currentTask_.status = quesail::MigrationTaskStatus::Pending;
    currentTask_.steps = quesail::defaultMigrationTaskSteps();
    currentTask_.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    setupUi();
    loadOrInitTaskMemory();
    syncCopilotSummary();
    populateConnections();
    refreshTaskSelector();
    refreshTaskListTable();
    updateTaskStatusBadge();
    refreshCheckpointSelector();
    refreshRemigrateTableSelector();
    updateActionStates();
}

DataTransferPane::~DataTransferPane() {
    cancelBackgroundSchemaDiscovery();
    stopOperation();
    if (activeAiCompletion_) activeAiCompletion_->cancel();
    if (schemaDiscoveryThread_) { schemaDiscoveryThread_->disconnect(this); schemaDiscoveryThread_->wait(); }
    if (activeThread_) { activeThread_->disconnect(this); activeThread_->wait(); }
    if (webhookThread_) webhookThread_->disconnect(this);
}

void DataTransferPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

void DataTransferPane::refreshConnections() {
    populateConnections();
    refreshCheckpointSelector();
    updateActionStates();
}

void DataTransferPane::setSourceSelection(const QString &profileId, const QString &schema) {
    const int idx = sourceConnSelect_->findData(profileId);
    if (idx >= 0) {
        QSignalBlocker b(sourceConnSelect_);
        sourceConnSelect_->setCurrentIndex(idx);
    }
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
    syncSelectToolTip(sourceConnSelect_); syncSelectToolTip(sourceSchemaSelect_);
    updateActionStates();
}

void DataTransferPane::setTargetSelection(const QString &profileId, const QString &schema) {
    const int idx = targetConnSelect_->findData(profileId);
    if (idx >= 0) {
        QSignalBlocker b(targetConnSelect_);
        targetConnSelect_->setCurrentIndex(idx);
    }
    if (!schema.isEmpty()) {
        customTargetSchema_ = schema;
        QSignalBlocker b(targetSchemaSelect_);
        int tIdx = targetSchemaSelect_->findData(schema);
        if (tIdx < 0) {
            targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), schema, schema);
            tIdx = targetSchemaSelect_->count() - 1;
        }
        targetSchemaSelect_->setCurrentIndex(tIdx);
        applyBadgeStyle(targetStatusBadge_,
                        discoveredTargetSchemas_.contains(schema, Qt::CaseInsensitive)
                            ? QStringLiteral("已存在")
                            : QStringLiteral("将自动创建"),
                        discoveredTargetSchemas_.contains(schema, Qt::CaseInsensitive)
                            ? QStringLiteral("success")
                            : QStringLiteral("warning"));
    } else {
        onConnectionChanged(Side::Target);
    }
    syncSelectToolTip(targetConnSelect_); syncSelectToolTip(targetSchemaSelect_);
    updateActionStates();
}

int DataTransferPane::currentPageIndex() const {
    return pageStack_ ? pageStack_->currentIndex() : 0;
}

void DataTransferPane::setCurrentPageIndex(int index) {
    if (!pageStack_ || index < 0 || index >= pageStack_->count())
        return;
    pageStack_->setCurrentIndex(index);
    if (index < stepButtons_.size() && stepButtons_[index]) {
        QSignalBlocker blocker(stepButtonGroup_);
        stepButtons_[index]->setChecked(true);
    }
    if (index == PageSqlPreviewAi)
        refreshPreviewObjectList();
    if (copilotPanel_) {
        static const QStringList stageNames = {
            QStringLiteral("S1-S3 连接与评估"),
            QStringLiteral("S4 对象与策略"),
            QStringLiteral("S4 SQL 预览与 AI"),
            QStringLiteral("S5-S6 执行监控"),
            QStringLiteral("S7-S8 结果与待处理")
        };
        copilotPanel_->setCurrentStage(stageNames.value(index, QStringLiteral("通用")), activePreviewObjectKey_);
    }
    updateActionStates();
}

// ============================================================================
// UI Construction
// ============================================================================

void DataTransferPane::startMigration(bool fromCheckpoint) {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    if (dstProfile->readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("开始迁移"),
                                            QStringLiteral("目标连接处于只读模式，禁止执行数据迁移。"));
        return;
    }
    if (!fromCheckpoint && !isAssessmentGateSatisfied()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("开始迁移"), assessmentGateBlockReason());
        setCurrentPageIndex(PageConnectAssess);
        return;
    }

    quesail::MigrationTaskPlan snapshot = buildTaskSnapshotFromUi();
    if (fromCheckpoint && !currentCheckpoint_.taskId.isEmpty()) {
        snapshot.taskId = currentCheckpoint_.taskId;
        if (currentTask_.taskId.trimmed().isEmpty())
            currentTask_.taskId = currentCheckpoint_.taskId;
        if (snapshot.objects.isEmpty())
            snapshot.selectionMode = quesail::ObjectSelectionMode::AllLive;
    } else {
        if (currentTask_.taskId.trimmed().isEmpty())
            currentTask_.taskId = generateUniqueTaskId(savedTasks_);
        snapshot.taskId = currentTask_.taskId;
        int selectedCount = 0;
        for (const auto &obj : snapshot.objects) {
            if (obj.selected)
                ++selectedCount;
        }
        if (snapshot.objects.isEmpty() && snapshot.sourceSchemas.isEmpty()) {
            quesail::ui::MessageDialog::information(this, QStringLiteral("开始迁移"),
                                                    QStringLiteral("请先选择源端连接和至少一个源 Schema。"));
            return;
        }
        if (!snapshot.objects.isEmpty() && selectedCount == 0) {
            quesail::ui::MessageDialog::information(this, QStringLiteral("开始迁移"),
                                                    QStringLiteral("请先在「对象与策略」中勾选至少一个迁移对象。"));
            return;
        }
        const QString dstName = (dstProfile->name.isEmpty() ? dstProfile->database : dstProfile->name) +
                                (snapshot.targetSchema.isEmpty() ? QString() : QStringLiteral(" · ") + snapshot.targetSchema);
        const QString confirmMsg = quesail::trText(QStringLiteral("即将执行跨库迁移至「%1」。\n对象策略：%2\n数据策略：%3\n标识命名策略：%4\n确认开始迁移吗？"))
                                       .arg(dstName,
                                            objectConflictLabel(snapshot.objectConflict),
                                            dataConflictLabel(snapshot.dataConflict),
                                            quesail::identifierCasePolicyLabel(snapshot.identifierCasePolicy));
        const auto ans = quesail::ui::MessageDialog::question(
            this, QStringLiteral("确认开始迁移"), confirmMsg,
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ans != QMessageBox::Yes)
            return;
    }

    const quesail::MigrationExecutionOptions opts = buildExecutionOptionsFromUi();

    resetExecutionMonitorUi(quesail::MigrationTaskReport{});
    currentStepLabel_->setText(QStringLiteral("当前步骤：S4 对象定义"));
    kpiElapsedEtaLabel_->setText(QStringLiteral("已耗时：0 ms / 预计剩余：计算中"));

    currentTaskLogs_.clear();
    execLogView_->clear();
    if (liveObjectModel_) {
        struct SeedEntry {
            int stageOrder = 99;
            int subRank = 0;
            int origIndex = 0;
            quesail::MigrationObjectResult item;
        };
        QVector<SeedEntry> seedList;
        seedList.reserve(snapshot.objects.size() * 2);
        int seq = 0;
        for (const auto &obj : snapshot.objects) {
            if (!obj.selected)
                continue;
            const int st = quesail::migrationStageOrder(obj.kind);
            quesail::MigrationObjectResult item;
            item.objectKey = obj.objectKey;
            item.schema = obj.schema;
            item.objectName = obj.name;
            item.targetName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
            item.kind = obj.kind;
            item.stageOrder = st;
            item.status = QStringLiteral("pending");
            item.sourceRows = (obj.kind == quesail::MigrationObjectKind::Table) ? obj.rowCount : 0;
            item.sourceDdl = obj.sourceDdl;
            item.targetDdl = obj.activeTargetDdl();
            seedList.push_back({st, 0, seq++, std::move(item)});

            if (obj.kind == quesail::MigrationObjectKind::Table) {
                if (obj.migrateData) {
                    quesail::MigrationObjectResult dataItem;
                    dataItem.objectKey = makeTableDataObjectKey(obj.schema, obj.name);
                    dataItem.parentObjectKey = obj.objectKey;
                    dataItem.schema = obj.schema;
                    dataItem.objectName = obj.name;
                    dataItem.targetName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
                    dataItem.kind = quesail::MigrationObjectKind::TableData;
                    dataItem.stageOrder = 3;
                    dataItem.status = QStringLiteral("pending");
                    dataItem.sourceRows = obj.rowCount;
                    dataItem.sourceDdl = obj.previewSelectSql;
                    dataItem.targetDdl = obj.previewInsertSql;
                    seedList.push_back({3, 0, seq++, std::move(dataItem)});
                }
                for (const auto &sub : obj.subObjects) {
                    if (!sub.selected)
                        continue;
                    int subRank = 3;
                    if (sub.kind == quesail::MigrationObjectKind::Index)
                        subRank = sub.unique ? 0 : 1;
                    else if (sub.kind == quesail::MigrationObjectKind::Constraint)
                        subRank = 2;
                    quesail::MigrationObjectResult subItem;
                    subItem.objectKey = sub.objectKey;
                    subItem.parentObjectKey = obj.objectKey;
                    subItem.schema = sub.schema;
                    subItem.objectName = QStringLiteral("%1.%2").arg(obj.name, sub.name);
                    subItem.targetName = sub.targetName.trimmed().isEmpty() ? sub.name : sub.targetName.trimmed();
                    subItem.kind = sub.kind;
                    subItem.stageOrder = 4;
                    subItem.status = QStringLiteral("pending");
                    subItem.sourceDdl = sub.sourceDdl;
                    subItem.targetDdl = sub.activeTargetDdl();
                    seedList.push_back({4, subRank, seq++, std::move(subItem)});
                }
            }
        }
        std::sort(seedList.begin(), seedList.end(), [](const SeedEntry &a, const SeedEntry &b) {
            if (a.stageOrder != b.stageOrder)
                return a.stageOrder < b.stageOrder;
            if (a.subRank != b.subRank)
                return a.subRank < b.subRank;
            return a.origIndex < b.origIndex;
        });
        QVector<quesail::MigrationObjectResult> seeded;
        seeded.reserve(seedList.size());
        for (auto &entry : seedList)
            seeded.push_back(std::move(entry.item));
        const int totalSeeded = seeded.size();
        liveObjectModel_->setAllObjects(std::move(seeded));
        applyLiveObjectFilters();
        updateLiveProgressTabTitle(totalSeeded);
    }
    if (execBottomTabs_) {
        execBottomTabs_->setCurrentIndex(0);
    }
    appendTaskLog(QStringLiteral("S4"), QStringLiteral("INFO"), snapshot.taskId,
                  quesail::trText(QStringLiteral("准备开始迁移任务 %1（线程数 %2）")).arg(snapshot.taskId).arg(opts.workerThreads));

    currentTask_.status = quesail::MigrationTaskStatus::Running;
    syncCurrentTaskSnapshot();
    persistCurrentTask();
    refreshTaskSelector();
    updateTaskStatusBadge();

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    activePause_ = std::make_shared<std::atomic_bool>(false);
    const auto cancel = activeCancel_;
    const auto pauseFlag = activePause_;

    const auto remoteReq = opts.enableAiAssist ? resolveRemoteAiRequest(dataDirectory_) : std::nullopt;
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &snapshot);
    auto memPtr = std::make_shared<quesail::MigrationTaskMemory>(currentMemory_);
    auto kbCopy = knowledgeBase_;
    quesail::MultiAgentRepairOptions maOpts;
    maOpts.maxParallelAgents = copilotPanel_ ? copilotPanel_->parallelAgentCount() : 3;
    maOpts.enableAdversarialCritic = !copilotPanel_ || copilotPanel_->adversarialCriticEnabled();
    maOpts.maxAdversarialRounds = qBound(1, currentMemory_.maxAutoRetryRounds, 3);
    const QString srcVer = !currentPortrait_.version.isEmpty() ? currentPortrait_.version : lastReport_.sourceVersion;
    const QString dstVer = !currentTargetPortrait_.version.isEmpty() ? currentTargetPortrait_.version : lastReport_.targetVersion;
    const QString dir = taskDirectory();

    auto planPtr = std::make_shared<quesail::MigrationTaskPlan>(std::move(snapshot));
    auto ckptPtr = std::make_shared<quesail::MigrationCheckpoint>(
        fromCheckpoint ? currentCheckpoint_ : quesail::MigrationCheckpoint{});
    auto reportPtr = std::make_shared<quesail::MigrationTaskReport>();
    auto preConvPtr = std::make_shared<quesail::MigrationAiPreConvertSummary>();
    QPointer<DataTransferPane> guarded(this);
    const auto tracked = quesail::ui::trackBackgroundTask(this, buildBackgroundTaskSpec(QStringLiteral("数据迁移"), srcProfile->name + QStringLiteral(" → ") + dstProfile->name), cancel);
    auto *thread = QThread::create([guarded, src = *srcProfile, dst = *dstProfile,
                                    planPtr, opts, ckptPtr, reportPtr, preConvPtr, memPtr, kbCopy,
                                    maOpts, srcVer, dstVer, dir, remoteReq, cancel, pauseFlag] {
        quesail::ui::safeRunWorker(
            "data-transfer-run",
            [&] {
                struct ParallelAiState {
                    QMutex mutex;
                    QWaitCondition cond;
                    QHash<QString, quesail::MigrationObjectPlan> readyObjects;
                    QSet<QString> finishedKeys;
                    QHash<QString, QString> aiStatusByObjectKey;
                    bool allDone = false;
                };

                auto execOpts = opts;
                QThread *aiThread = nullptr;
                std::shared_ptr<ParallelAiState> aiState;
                std::shared_ptr<quesail::MigrationTaskPlan> aiPlanCopy;
                std::shared_ptr<quesail::MigrationTaskMemory> aiMemCopy;

                if (remoteReq && memPtr->autonomyMode != quesail::MigrationAiAutonomyMode::Advisory) {
                    int manualPending = 0;
                    for (const auto &o : planPtr->objects) {
                        if (o.selected && !o.manuallyEdited &&
                            o.conversionStatus == quesail::DdlConversionStatus::ManualRequired &&
                            o.disposition != quesail::ConversionDisposition::Skippable && o.allowAiSuggestion) {
                            ++manualPending;
                        }
                    }
                    if (manualPending > 0 && !(cancel && cancel->load())) {
                        quesail::ui::postToGui(guarded, [guarded, manualPending] {
                            guarded->appendTaskLog(
                                QStringLiteral("S4"), QStringLiteral("INFO"), guarded->currentTask_.taskId,
                                quesail::trText(QStringLiteral("检测到 %1 个高风险对象，已启动后台并行 AI 等价转换（与表结构/数据迁移并发执行）..."))
                                    .arg(manualPending));
                            if (guarded->copilotPanel_) {
                                guarded->copilotPanel_->appendActivityLine(
                                    quesail::trText(QStringLiteral("S4 并行 AI 预转换：已与迁移任务同步启动，处理 %1 个高风险对象")).arg(manualPending));
                            }
                        });

                        aiState = std::make_shared<ParallelAiState>();
                        aiPlanCopy = std::make_shared<quesail::MigrationTaskPlan>(*planPtr);
                        aiMemCopy = std::make_shared<quesail::MigrationTaskMemory>(*memPtr);

                        aiThread = QThread::create([guarded, src, dst, aiPlanCopy, aiMemCopy, aiState, preConvPtr,
                                                    kbCopy, maOpts, srcVer, dstVer, dir, remoteReq, cancel]() mutable {
                            quesail::ui::safeRunWorker("data-transfer-ai", [&] {
                                const auto finishGuard = qScopeGuard([aiState] {
                                    QMutexLocker lk(&aiState->mutex);
                                    aiState->allDone = true;
                                    aiState->cond.wakeAll();
                                });
                                const auto invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
                                const auto toolInvoker = quesail::makeBlockingRemoteToolAiInvoker(*remoteReq, 45000);
                                auto preCb = [guarded](const quesail::MigrationAutoHealEvent &ev) {
                                    quesail::ui::postToGui(guarded, [guarded, ev] {
                                        if (guarded->copilotPanel_) {
                                            guarded->copilotPanel_->appendActivityLine(
                                                QStringLiteral("[%1] %2: %3").arg(ev.status, ev.objectKey, ev.detail));
                                        }
                                    });
                                };
                                auto onObjDone = [src, dst, aiPlanCopy, aiState](
                                                     const quesail::MigrationObjectPlan &doneObj, const QString &aiStatus) {
                                    quesail::MigrationObjectPlan aligned = doneObj;
                                    quesail::alignSingleObjectIdentifierCaseAndSchema(src, dst, *aiPlanCopy, aligned);
                                    QMutexLocker lk(&aiState->mutex);
                                    aiState->readyObjects.insert(aligned.objectKey, std::move(aligned));
                                    aiState->finishedKeys.insert(doneObj.objectKey);
                                    if (!aiStatus.isEmpty())
                                        aiState->aiStatusByObjectKey.insert(doneObj.objectKey, aiStatus);
                                    aiState->cond.wakeAll();
                                };
                                *preConvPtr = quesail::preConvertManualObjectsWithAi(
                                    *aiMemCopy, dir, *aiPlanCopy, src.driver, srcVer, dst.driver, dstVer,
                                    maOpts, invoker, toolInvoker, &kbCopy, preCb, cancel, onObjDone);
                            }, [](const QString &) {});
                        });
                        aiThread->setStackSize(quesail::sql::compiler::workerStackBytes);
                        aiThread->start();

                        execOpts.prepareObjectBeforeExecute = [aiState, cancel](quesail::MigrationObjectPlan &obj) {
                            QMutexLocker lk(&aiState->mutex);
                            while (!aiState->finishedKeys.contains(obj.objectKey) && !aiState->allDone &&
                                   !(cancel && cancel->load())) {
                                aiState->cond.wait(&aiState->mutex, 100);
                            }
                            const auto it = aiState->readyObjects.constFind(obj.objectKey);
                            if (it != aiState->readyObjects.constEnd()) {
                                obj.convertedDdl = it->convertedDdl;
                                obj.conversionStatus = it->conversionStatus;
                                obj.conversionNotes = it->conversionNotes;
                                obj.aiPreConverted = it->aiPreConverted;
                                obj.disposition = it->disposition;
                                obj.targetName = it->targetName;
                            }
                        };
                    }
                }

                const auto joinAiThread = qScopeGuard([&] {
                    if (aiThread) {
                        aiThread->wait();
                        delete aiThread;
                        aiThread = nullptr;
                    }
                });

                *reportPtr = quesail::runMigrationTask(
                    src, dst, *planPtr, execOpts, ckptPtr.get(), cancel, pauseFlag,
                    [guarded](const quesail::MigrationProgressUpdate &u) {
                        quesail::ui::postToGui(guarded, [guarded, u] {
                            guarded->applyProgressUpdateToUi(u);
                        });
                    });

                if (aiThread) {
                    aiThread->wait();
                    delete aiThread;
                    aiThread = nullptr;

                    if (aiPlanCopy) {
                        QHash<QString, int> planIdxByKey;
                        planIdxByKey.reserve(planPtr->objects.size());
                        for (int i = 0; i < planPtr->objects.size(); ++i)
                            planIdxByKey.insert(planPtr->objects.at(i).objectKey, i);
                        for (const auto &aiObj : aiPlanCopy->objects) {
                            const int idx = planIdxByKey.value(aiObj.objectKey, -1);
                            if (idx < 0)
                                continue;
                            auto &dstObj = planPtr->objects[idx];
                            if (dstObj.manuallyEdited)
                                continue;
                            if (aiObj.aiPreConverted && !dstObj.aiPreConverted) {
                                quesail::MigrationObjectPlan aligned = aiObj;
                                quesail::alignSingleObjectIdentifierCaseAndSchema(src, dst, *aiPlanCopy, aligned);
                                dstObj.convertedDdl = aligned.convertedDdl;
                                dstObj.conversionStatus = aligned.conversionStatus;
                                dstObj.conversionNotes = aligned.conversionNotes;
                                dstObj.aiPreConverted = aligned.aiPreConverted;
                                dstObj.disposition = aligned.disposition;
                                dstObj.targetName = aligned.targetName;
                            }
                        }
                    }
                    if (aiMemCopy) {
                        for (auto it = aiMemCopy->l3Attempts.cbegin(); it != aiMemCopy->l3Attempts.cend(); ++it) {
                            for (const auto &att : it.value()) {
                                const auto &existing = memPtr->l3Attempts[it.key()];
                                const bool dup = std::any_of(existing.cbegin(), existing.cend(),
                                                             [&](const auto &old) {
                                                                 return old.stepId == att.stepId &&
                                                                        old.outcome == att.outcome &&
                                                                        old.triedSqlHash == att.triedSqlHash &&
                                                                        old.errorMessage == att.errorMessage;
                                                             });
                                if (!dup)
                                    quesail::recordMigrationAttempt(*memPtr, it.key(), att);
                            }
                        }
                    }
                }
            },
            [reportPtr](const QString &err) {
                quesail::MigrationErrorRecord rec;
                rec.category = quesail::MigrationErrorCategory::Other;
                rec.rawMessage = err;
                reportPtr->errors.push_back(std::move(rec));
            });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, tracked, planPtr, ckptPtr, reportPtr, preConvPtr, memPtr,
                                               enableAi = opts.enableAiAssist, src = *srcProfile, dst = *dstProfile] {
        const QString errMsg = reportPtr->errors.isEmpty() ? QString{} : reportPtr->errors.first().rawMessage;
        tracked->finish({quesail::trText(QStringLiteral("共迁移 %1 行，错误 %2 项")).arg(reportPtr->totalMigratedRows).arg(reportPtr->errors.size()), errMsg, {}, {}, reportPtr->cancelled, {}});
        if (!guarded) return;
        setTaskBusy(false); activeCancel_.reset(); activePause_.reset(); activeThread_.clear();
        currentMemory_ = *memPtr; currentPlan_ = std::move(*planPtr); currentCheckpoint_ = std::move(*ckptPtr);
        lastSourceProfile_ = src; lastTargetProfile_ = dst;
        objectModel_->setPlan(&currentPlan_); rebuildObjectTree(); applyObjectFilters();
        refreshPreviewObjectList(); refreshRemigrateTableSelector(); refreshCheckpointSelector();

        if (!preConvPtr->aiStatusByObjectKey.isEmpty()) {
            for (auto &repObj : reportPtr->objects) {
                if (repObj.status == QLatin1String("failed") &&
                    preConvPtr->aiStatusByObjectKey.contains(repObj.objectKey)) {
                    const QString st = preConvPtr->aiStatusByObjectKey.value(repObj.objectKey);
                    if (!repObj.errorSummary.contains(st))
                        repObj.errorSummary = QStringLiteral("[%1]\n%2").arg(st, repObj.errorSummary);
                }
            }
            for (auto &errRec : reportPtr->errors) {
                if (preConvPtr->aiStatusByObjectKey.contains(errRec.objectKey)) {
                    const QString st = preConvPtr->aiStatusByObjectKey.value(errRec.objectKey);
                    errRec.suggestedAction = QStringLiteral("[%1] %2").arg(st, errRec.suggestedAction);
                }
            }
        }

        if (reportPtr->paused)
            currentTask_.status = quesail::MigrationTaskStatus::Paused;
        else if (reportPtr->cancelled || !reportPtr->errors.isEmpty())
            currentTask_.status = quesail::MigrationTaskStatus::CompletedWithErrors;
        else
            currentTask_.status = quesail::MigrationTaskStatus::Completed;

        if (preConvPtr->totalManualFound > 0) {
            appendTaskLog(QStringLiteral("S4"), QStringLiteral("INFO"), currentTask_.taskId,
                          quesail::trText(QStringLiteral("AI 前置预转换统计：共 %1 项高风险对象，已转警告放行 %2 项，候选草稿 %3 项"))
                              .arg(preConvPtr->totalManualFound)
                              .arg(preConvPtr->preConvertedCount)
                              .arg(preConvPtr->draftOnlyCount));
        }

        appendTaskLog(QStringLiteral("S8"),
                      reportPtr->errors.isEmpty() ? QStringLiteral("INFO") : QStringLiteral("WARN"),
                      currentTask_.taskId,
                      reportPtr->paused
                          ? QStringLiteral("迁移任务已暂停并保存断点")
                          : quesail::trText(QStringLiteral("迁移任务结束：共迁移 %1 行，错误 %2 项"))
                                .arg(reportPtr->totalMigratedRows)
                                .arg(reportPtr->errors.size()));

        if (liveObjectModel_) {
            liveObjectModel_->setAllObjects(reportPtr->objects);
            applyLiveObjectFilters();
            updateLiveProgressTabTitle(reportPtr->objects.size());
        }
        populateResultViews(*reportPtr);
        syncCurrentTaskSnapshot();
        for (const auto &errRec : reportPtr->errors) {
            if (!errRec.resolvedManually) {
                quesail::MigrationAttemptEntry att;
                att.stepId = errRec.stepId;
                att.phase = errRec.phase;
                att.errorCategory = errRec.category;
                att.errorCode = errRec.errorCode;
                att.errorMessage = errRec.rawMessage;
                att.triedSqlPreview = errRec.failedSql;
                att.outcome = QStringLiteral("failed");
                quesail::recordMigrationAttempt(currentMemory_, errRec.objectKey, std::move(att));
            }
        }
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
        triggerWebhookNotificationIfNeeded(*reportPtr);
        setCurrentPageIndex(PageResultPending);
        updateActionStates();

        if (enableAi && !reportPtr->paused && !reportPtr->cancelled && !reportPtr->errors.isEmpty() &&
            currentMemory_.autonomyMode == quesail::MigrationAiAutonomyMode::GuardedAutoHeal) {
            runAiBatchAutoHealAsync(true);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::resetExecutionMonitorUi(const quesail::MigrationTaskReport &report) {
    resetExecutionMonitorWidgets(
        {currentStepLabel_, kpiActiveThreadsLabel_, kpiElapsedEtaLabel_, kpiRowsLabel_,
         kpiCurrentObjLabel_, kpiSpeedLabel_, liveErrorJumpButton_, totalProgressBar_,
         s4ProgressBar_, s5ProgressBar_, s6ProgressBar_, tableProgressBar_, viewProgressBar_,
         routineProgressBar_, otherProgressBar_, liveStatusFilter_, liveSearchInput_,
         logStepFilter_, logLevelFilter_, logSearchInput_},
        report, currentTask_.status);
}

void DataTransferPane::applyProgressUpdateToUi(const quesail::MigrationProgressUpdate &u) {
    auto applyBar = [](QProgressBar *bar, int done, int total) {
        if (!bar)
            return;
        if (total <= 0) {
            bar->setRange(0, 1);
            bar->setValue(0);
        } else {
            bar->setRange(0, total);
            bar->setValue(qBound(0, done, total));
        }
    };

    totalProgressBar_->setRange(0, 100);
    totalProgressBar_->setValue(qBound(0, u.overallWeightedPercent, 100));
    applyBar(s4ProgressBar_, u.s4Done, u.s4Total);
    applyBar(s5ProgressBar_, u.s5TablesDone, u.s5TablesTotal);
    applyBar(s6ProgressBar_, u.s6Done, u.s6Total);
    applyBar(tableProgressBar_, u.completedTables, u.totalTables);
    applyBar(viewProgressBar_, u.completedViews, u.totalViews);
    applyBar(routineProgressBar_, u.completedRoutines, u.totalRoutines);
    applyBar(otherProgressBar_, u.completedOther, u.totalOther);

    currentStepLabel_->setText(
        quesail::trText(QStringLiteral("当前步骤：%1")).arg(u.currentStep.isEmpty() ? QStringLiteral("执行中") : u.currentStep));
    kpiActiveThreadsLabel_->setText(quesail::trText(QStringLiteral("活跃线程：%1")).arg(u.activeThreads));
    const QString etaText = (u.estimatedRemainingSeconds >= 0)
                                ? formatDurationMs(u.estimatedRemainingSeconds * 1000)
                                : QStringLiteral("计算中");
    kpiElapsedEtaLabel_->setText(
        quesail::trText(QStringLiteral("已耗时：%1 / 预计剩余：%2")).arg(formatDurationMs(u.elapsedMs), etaText));

    kpiRowsLabel_->setText(
        quesail::trText(QStringLiteral("已迁移：%1 / %2 行")).arg(u.migratedRows).arg(u.estimatedTotalRows));
    kpiCurrentObjLabel_->setText(
        quesail::trText(QStringLiteral("当前对象：%1")).arg(u.currentObject.isEmpty() ? QStringLiteral("处理中") : u.currentObject));
    kpiSpeedLabel_->setText(
        quesail::trText(QStringLiteral("实时吞吐：%1 行/秒 · %2 MB/秒"))
            .arg(QString::number(u.rowsPerSecond, 'f', 0))
            .arg(QString::number(u.mbPerSecond, 'f', 2)));

    if (u.hasObjectUpdate && liveObjectModel_) {
        liveObjectModel_->upsertObject(u.objectUpdate);
    }
    if (u.hasObjectUpdate || u.totalObjects > 0) {
        updateLiveProgressTabTitle(u.totalObjects);
    }

    if (u.errorCount > 0) {
        liveErrorJumpButton_->setText(quesail::trText(QStringLiteral("查看待修复队列 (%1)")).arg(u.errorCount));
        liveErrorJumpButton_->show();
    }
    if (!u.logLine.trimmed().isEmpty()) {
        appendTaskLog(extractStepIdFromCurrentStep(u.currentStep),
                      inferLogLevel(u.logLine, u.errorCount),
                      u.currentObject,
                      u.logLine);
    }
}

void DataTransferPane::refreshRemigrateTableSelector() {
    if (!remigrateTableSelect_)
        return;
    const QString prevKey = remigrateTableSelect_->currentData().toString();
    QSignalBlocker b(remigrateTableSelect_);
    remigrateTableSelect_->clear();

    for (const auto &obj : currentPlan_.objects) {
        if (obj.kind != quesail::MigrationObjectKind::Table)
            continue;
        const QString srcName = obj.schema.isEmpty() ? obj.name : (obj.schema + QLatin1Char('.') + obj.name);
        const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        const QString label = (srcName == tgtName) ? srcName : QStringLiteral("%1 -> %2").arg(srcName, tgtName);
        remigrateTableSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("table")), label, obj.objectKey);
    }
    if (remigrateTableSelect_->count() == 0) {
        remigrateTableSelect_->addItem(QStringLiteral("暂无可重迁的表"), QString{});
    } else if (!prevKey.isEmpty()) {
        const int idx = remigrateTableSelect_->findData(prevKey);
        if (idx >= 0)
            remigrateTableSelect_->setCurrentIndex(idx);
    }
}

void DataTransferPane::remigrateSelectedTable() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;
    const QString objectKey = remigrateTableSelect_->currentData().toString().trimmed();
    if (objectKey.isEmpty())
        return;

    const auto ans = quesail::ui::MessageDialog::warning(
        this,
        QStringLiteral("单表重迁"),
        QStringLiteral("将清空目标表已写入数据并从起点重新迁移，确定继续吗？"),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    if (dstProfile->readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("单表重迁"),
                                            QStringLiteral("目标连接处于只读模式，禁止执行单表重迁。"));
        return;
    }

    const quesail::MigrationExecutionOptions opts = buildExecutionOptionsFromUi();
    quesail::MigrationTaskPlan snapshot = buildTaskSnapshotFromUi();
    appendTaskLog(QStringLiteral("S5"), QStringLiteral("INFO"), objectKey,
                  QStringLiteral("开始单表重新迁移（清空目标表后重迁）"));

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    auto planPtr = std::make_shared<quesail::MigrationTaskPlan>(std::move(snapshot));
    auto ckptPtr = std::make_shared<quesail::MigrationCheckpoint>(currentCheckpoint_);
    auto reportPtr = std::make_shared<quesail::MigrationTaskReport>();
    QPointer<DataTransferPane> guarded(this);
    const auto tracked = quesail::ui::trackBackgroundTask(this, buildBackgroundTaskSpec(QStringLiteral("单表重新迁移"), objectKey), cancel);
    auto *thread = QThread::create([guarded, src = *srcProfile, dst = *dstProfile,
                                    planPtr, objectKey, opts, ckptPtr, reportPtr, cancel] {
        quesail::ui::safeRunWorker(
            "data-transfer-remigrate",
            [&] {
                *reportPtr = quesail::remigrateSingleTable(
                    src, dst, *planPtr, objectKey, opts, ckptPtr.get(), cancel,
                    [guarded](const quesail::MigrationProgressUpdate &u) {
                        quesail::ui::postToGui(guarded, [guarded, u] {
                            guarded->applyProgressUpdateToUi(u);
                        });
                    });
            },
            [reportPtr, objectKey](const QString &err) {
                quesail::MigrationErrorRecord rec;
                rec.objectKey = objectKey;
                rec.category = quesail::MigrationErrorCategory::Other;
                rec.rawMessage = err;
                reportPtr->errors.push_back(std::move(rec));
            });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, tracked, planPtr, ckptPtr, reportPtr, objectKey,
                                               src = *srcProfile, dst = *dstProfile] {
        const QString errMsg = reportPtr->errors.isEmpty() ? QString{} : reportPtr->errors.first().rawMessage;
        tracked->finish({reportPtr->errors.isEmpty() ? QStringLiteral("单表重迁完成") : QStringLiteral("单表重迁存在失败项"), errMsg, {}, {}, reportPtr->cancelled, {}});
        if (!guarded) return;
        setTaskBusy(false); activeCancel_.reset(); activeThread_.clear();
        currentPlan_ = std::move(*planPtr); currentCheckpoint_ = std::move(*ckptPtr);
        lastSourceProfile_ = src; lastTargetProfile_ = dst;
        objectModel_->setPlan(&currentPlan_); refreshPreviewObjectList();
        refreshRemigrateTableSelector(); refreshCheckpointSelector();

        if (lastReport_.objects.isEmpty()) {
            lastReport_ = *reportPtr;
        } else {
            QHash<QString, quesail::MigrationObjectResult> newByKey;
            for (const auto &r : reportPtr->objects)
                newByKey.insert(r.objectKey, r);
            for (auto &orig : lastReport_.objects) {
                if (newByKey.contains(orig.objectKey))
                    orig = newByKey.take(orig.objectKey);
            }
            for (auto it = newByKey.cbegin(); it != newByKey.cend(); ++it)
                lastReport_.objects.push_back(it.value());

            QVector<quesail::MigrationErrorRecord> mergedErrors;
            for (const auto &e : lastReport_.errors) {
                if (e.objectKey != objectKey)
                    mergedErrors.push_back(e);
            }
            for (const auto &e : reportPtr->errors)
                mergedErrors.push_back(e);
            lastReport_.errors = std::move(mergedErrors);
            lastReport_.errorCategoryCounts.clear();
            for (const auto &e : lastReport_.errors)
                lastReport_.errorCategoryCounts[e.category] = lastReport_.errorCategoryCounts.value(e.category, 0) + 1;
            if (!reportPtr->verification.rowCounts.isEmpty() || !reportPtr->verification.foreignKeyChecks.isEmpty())
                lastReport_.verification = reportPtr->verification;
        }

        const bool hasFailed = !reportPtr->errors.isEmpty() || reportPtr->cancelled;
        currentTask_.status = hasFailed
                                  ? quesail::MigrationTaskStatus::CompletedWithErrors
                                  : quesail::MigrationTaskStatus::Completed;
        appendTaskLog(QStringLiteral("S5"),
                      hasFailed ? QStringLiteral("ERROR") : QStringLiteral("INFO"),
                      objectKey,
                      hasFailed ? QStringLiteral("单表重迁存在失败项") : QStringLiteral("单表重迁完成"));

        if (liveObjectModel_) {
            liveObjectModel_->setAllObjects(lastReport_.objects);
            applyLiveObjectFilters();
            updateLiveProgressTabTitle(lastReport_.objects.size());
        }
        populateResultViews(lastReport_);
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::pauseMigration() {
    if (!activePause_)
        return;
    activePause_->store(true);
    appendTaskLog(QStringLiteral("S5"), QStringLiteral("WARN"), currentTask_.taskId,
                  QStringLiteral("已请求暂停迁移，当前批次完成后将保持断点暂停"));
    updateActionStates();
}

void DataTransferPane::resumeMigration() {
    if (!activePause_)
        return;
    activePause_->store(false);
    appendTaskLog(QStringLiteral("S5"), QStringLiteral("INFO"), currentTask_.taskId,
                  QStringLiteral("已恢复迁移任务执行"));
    updateActionStates();
}

void DataTransferPane::stopOperation() {
    if (activePause_)
        activePause_->store(false);
    if (activeCancel_)
        activeCancel_->store(true);
    if (activeAiCompletion_)
        activeAiCompletion_->cancel();
    if (busy_) {
        appendTaskLog(QStringLiteral("S5"), QStringLiteral("WARN"), currentTask_.taskId,
                      QStringLiteral("正在停止当前后台任务"));
    }
    updateActionStates();
}

void DataTransferPane::appendExecLog(const QString &line) {
    if (!execLogView_ || line.trimmed().isEmpty())
        return;
    appendTaskLog(QStringLiteral("S5"), inferLogLevel(line, 0), {}, line);
}

void DataTransferPane::appendTaskLog(const QString &stepId, const QString &level,
                                     const QString &objectName, const QString &message) {
    if (message.trimmed().isEmpty())
        return;
    quesail::MigrationTaskLogEntry entry;
    entry.timestamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    entry.stepId = stepId.trimmed().isEmpty() ? QStringLiteral("S5") : stepId.trimmed().toUpper();
    entry.level = level.trimmed().isEmpty() ? QStringLiteral("INFO") : level.trimmed().toUpper();
    entry.objectName = objectName.trimmed();
    entry.message = message.trimmed();

    currentTaskLogs_.push_back(entry);
    if (currentTaskLogs_.size() > kMaxLogLines)
        currentTaskLogs_.remove(0, currentTaskLogs_.size() - kMaxLogLines);
    currentTask_.logs = currentTaskLogs_;

    if (!execLogView_)
        return;
    const QString stepFilter = logStepFilter_ ? logStepFilter_->currentData().toString() : QStringLiteral("ALL");
    const QString levelFilter = logLevelFilter_ ? logLevelFilter_->currentData().toString() : QStringLiteral("ALL");
    const QString searchFilter = logSearchInput_ ? logSearchInput_->text() : QString{};
    if (!quesail::filterMigrationLogs({entry}, stepFilter, levelFilter, searchFilter).isEmpty())
        execLogView_->appendPlainText(formatTaskLogLine(entry));
}

void DataTransferPane::refreshFilteredLogs() {
    if (!execLogView_)
        return;
    const QString stepFilter = logStepFilter_ ? logStepFilter_->currentData().toString() : QStringLiteral("ALL");
    const QString levelFilter = logLevelFilter_ ? logLevelFilter_->currentData().toString() : QStringLiteral("ALL");
    const QString searchFilter = logSearchInput_ ? logSearchInput_->text() : QString{};
    const auto filtered = quesail::filterMigrationLogs(currentTaskLogs_, stepFilter, levelFilter, searchFilter);
    execLogView_->clear();
    for (const auto &entry : filtered)
        execLogView_->appendPlainText(formatTaskLogLine(entry));
}

void DataTransferPane::applyLiveObjectFilters() {
    if (!liveObjectModel_)
        return;
    const QString status = liveStatusFilter_ ? liveStatusFilter_->currentData().toString() : QString{};
    const QString search = liveSearchInput_ ? liveSearchInput_->text() : QString{};
    liveObjectModel_->setFilters({}, status, search);
}

void DataTransferPane::updateLiveProgressTabTitle(int totalHint) {
    if (!execBottomTabs_ || !liveObjectModel_)
        return;
    const int total = qMax(liveObjectModel_->totalCount(), totalHint);
    const int done = liveObjectModel_->completedCount();
    if (total > 0) {
        execBottomTabs_->setTabText(
            0, quesail::trText(QStringLiteral("全部对象处理进度 (%1/%2)")).arg(qMin(done, total)).arg(total));
    } else {
        execBottomTabs_->setTabText(0, QStringLiteral("全部对象处理进度"));
    }
}

void DataTransferPane::triggerWebhookNotificationIfNeeded(const quesail::MigrationTaskReport &report) {
    if (!webhookUrlInput_)
        return;
    const QString url = webhookUrlInput_->text().trimmed();
    if (url.isEmpty())
        return;

    QString eventName;
    if (report.paused && notifyPauseCheck_ && notifyPauseCheck_->isChecked())
        eventName = QStringLiteral("paused");
    else if ((report.cancelled || !report.errors.isEmpty()) && notifyFailureCheck_ && notifyFailureCheck_->isChecked())
        eventName = QStringLiteral("failed");
    else if (!report.paused && !report.cancelled && report.errors.isEmpty() &&
             notifyCompleteCheck_ && notifyCompleteCheck_->isChecked())
        eventName = QStringLiteral("completed");

    if (eventName.isEmpty())
        return;

    const QJsonObject payload = quesail::buildMigrationNotificationPayload(currentTask_, eventName);
    auto errOut = std::make_shared<QString>();
    auto okOut = std::make_shared<bool>(false);
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([url, payload, errOut, okOut] {
        quesail::ui::safeRunWorker(
            "data-transfer-webhook",
            [&] { *okOut = quesail::sendMigrationWebhookNotification(url, payload, errOut.get()); },
            [errOut, okOut](const QString &err) {
                *okOut = false;
                *errOut = err;
            });
    });
    webhookThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, eventName, errOut, okOut] {
        if (!guarded)
            return;
        webhookThread_.clear();
        if (*okOut) {
            appendTaskLog(QStringLiteral("S8"), QStringLiteral("INFO"), eventName,
                          quesail::trText(QStringLiteral("Webhook 通知发送成功（事件：%1）")).arg(eventName));
        } else {
            appendTaskLog(QStringLiteral("S8"), QStringLiteral("WARN"), eventName,
                          errOut->isEmpty() ? QStringLiteral("Webhook 通知发送失败") : *errOut);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

// ============================================================================
// Page 5 Actions: Pending Queue, Post-Verification, Reports
// ============================================================================
void DataTransferPane::populateResultViews(const quesail::MigrationTaskReport &report, bool selectOverviewTab) {
    lastReport_ = report;

    int okCount = 0, failCount = 0, warnCount = 0, skipCount = 0;
    for (const auto &obj : lastReport_.objects) {
        if (obj.status == QLatin1String("success") || obj.status == QLatin1String("resolved"))
            ++okCount;
        else if (obj.status == QLatin1String("failed"))
            ++failCount;
        else if (obj.status == QLatin1String("warning"))
            ++warnCount;
        else if (obj.status == QLatin1String("skipped"))
            ++skipCount;
    }

    int unresolvedErrors = 0;
    for (const auto &err : lastReport_.errors) {
        if (!err.resolvedManually)
            ++unresolvedErrors;
    }
    failCount = qMax(failCount, unresolvedErrors);

    applyBadgeStyle(sumSuccessBadge_, quesail::trText(QStringLiteral("成功 %1")).arg(okCount), QStringLiteral("success"));
    applyBadgeStyle(sumFailedBadge_, quesail::trText(QStringLiteral("失败 %1")).arg(failCount),
                    failCount > 0 ? QStringLiteral("danger") : QStringLiteral("neutral"));
    applyBadgeStyle(sumWarningBadge_, quesail::trText(QStringLiteral("警告 %1")).arg(warnCount),
                    warnCount > 0 ? QStringLiteral("warning") : QStringLiteral("neutral"));
    applyBadgeStyle(sumSkippedBadge_, quesail::trText(QStringLiteral("跳过 %1")).arg(skipCount), QStringLiteral("neutral"));
    applyBadgeStyle(sumRowsBadge_, quesail::trText(QStringLiteral("已迁移 %1 行")).arg(lastReport_.totalMigratedRows),
                    QStringLiteral("dev"));
    applyBadgeStyle(sumElapsedBadge_, quesail::trText(QStringLiteral("耗时 %1")).arg(formatDurationMs(lastReport_.elapsedMs)),
                    QStringLiteral("neutral"));
    if (sumStorageBadge_) {
        const QString spaceText = lastReport_.targetTotalBytes > 0
                                      ? quesail::formatMigrationBytes(lastReport_.targetTotalBytes)
                                      : QStringLiteral("-");
        applyBadgeStyle(sumStorageBadge_, quesail::trText(QStringLiteral("目标空间 %1")).arg(spaceText), QStringLiteral("neutral"));
    }

    rebuildSummaryStrips(lastReport_);

    pendingErrorModel_->setErrors(&lastReport_.errors);
    applyPendingFilters();
    if (pendingErrorModel_->rowCount() > 0) {
        pendingErrorTableView_->selectRow(0);
        onPendingErrorSelected();
    } else {
        onPendingErrorSelected();
    }

    populateVerificationTables(lastReport_.verification);

    reportModel_->setObjects(lastReport_.objects);
    applyReportFilters();

    if (reportDashboard_)
        reportDashboard_->setReport(lastReport_);
    syncCopilotSummary();

    if (resultSubTabs_) {
        resultSubTabs_->setTabText(0, quesail::trText(QStringLiteral("全部对象处理情况 (%1)")).arg(lastReport_.objects.size()));
        resultSubTabs_->setTabText(1, quesail::trText(QStringLiteral("待处理错误队列 (%1)")).arg(unresolvedErrors));
        if (resultSubTabs_->count() > 3) {
            if (lastReport_.objects.isEmpty() && lastReport_.errors.isEmpty() && lastReport_.elapsedMs == 0) {
                resultSubTabs_->setTabText(3, QStringLiteral("迁移分析报告"));
            } else {
                const auto analysis = quesail::analyzeMigrationReport(lastReport_);
                resultSubTabs_->setTabText(3, quesail::trText(QStringLiteral("迁移分析报告 (%1分 · %2)"))
                                                  .arg(analysis.healthScore)
                                                  .arg(analysis.healthGrade));
            }
        }
        if (selectOverviewTab)
            resultSubTabs_->setCurrentIndex(0);
    }

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    const QString effTargetSchema = !currentPlan_.targetSchema.trimmed().isEmpty()
                                        ? currentPlan_.targetSchema.trimmed()
                                        : (targetSchemaSelect_ ? targetSchemaSelect_->currentData().toString().trimmed()
                                                               : QString{});
    if (srcOpt && pendingSourceDdlView_)
        pendingSourceDdlView_->setHighlightDialect(highlightDialectForDriver(srcOpt->driver));
    if (dstOpt) {
        if (pendingFailedSqlView_)
            pendingFailedSqlView_->setHighlightDialect(highlightDialectForDriver(dstOpt->driver));
        pendingFixDdlEditor_->setDiagnosticContext(
            dstOpt->driver, quesail::metadataDatabase(*dstOpt, dstOpt->database),
            effTargetSchema, false, quesail::compilerServerVersions(*dstOpt));
    }
    onReportObjectSelected();

    updateActionStates();
}

void DataTransferPane::rebuildSummaryStrips(const quesail::MigrationTaskReport &report) {
    if (!stepElapsedStrip_ || !stepElapsedLayout_ || !errorCategoryStrip_ || !errorCategoryLayout_)
        return;

    while (stepElapsedLayout_->count() > 0) {
        if (QLayoutItem *item = stepElapsedLayout_->takeAt(0))
            delete item;
    }
    while (errorCategoryLayout_->count() > 0) {
        if (QLayoutItem *item = errorCategoryLayout_->takeAt(0))
            delete item;
    }
    qDeleteAll(dynamicSummaryBadges_);
    dynamicSummaryBadges_.clear();

    if (!report.stepElapsedMs.isEmpty()) {
        auto *title = new QLabel(QStringLiteral("步骤耗时"), stepElapsedStrip_);
        title->setStyleSheet(QStringLiteral("font-weight:600;"));
        dynamicSummaryBadges_.push_back(title);
        stepElapsedLayout_->addWidget(title);

        const QStringList stepOrder = {QStringLiteral("S1"), QStringLiteral("S2"), QStringLiteral("S3"),
                                       QStringLiteral("S4"), QStringLiteral("S5"), QStringLiteral("S6"),
                                       QStringLiteral("S7"), QStringLiteral("S8")};
        for (const QString &stepKey : stepOrder) {
            if (!report.stepElapsedMs.contains(stepKey))
                continue;
            const qint64 ms = report.stepElapsedMs.value(stepKey);
            auto *badge = quesail::ui::makeBadgeLabel(
                QStringLiteral("%1 %2").arg(stepKey, formatDurationMs(ms)),
                QStringLiteral("neutral"),
                stepElapsedStrip_);
            dynamicSummaryBadges_.push_back(badge);
            stepElapsedLayout_->addWidget(badge);
        }
        stepElapsedLayout_->addStretch();
        stepElapsedStrip_->show();
    } else {
        stepElapsedStrip_->hide();
    }

    if (!report.errorCategoryCounts.isEmpty()) {
        auto *title = new QLabel(QStringLiteral("失败分类分布"), errorCategoryStrip_);
        title->setStyleSheet(QStringLiteral("font-weight:600;"));
        dynamicSummaryBadges_.push_back(title);
        errorCategoryLayout_->addWidget(title);

        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it) {
            if (it.value() <= 0)
                continue;
            auto *badge = quesail::ui::makeBadgeLabel(
                QStringLiteral("%1 %2").arg(quesail::migrationErrorCategoryLabel(it.key())).arg(it.value()),
                QStringLiteral("danger"),
                errorCategoryStrip_);
            dynamicSummaryBadges_.push_back(badge);
            errorCategoryLayout_->addWidget(badge);
        }
        errorCategoryLayout_->addStretch();
        errorCategoryStrip_->show();
    } else {
        errorCategoryStrip_->hide();
    }
}


void DataTransferPane::runVerificationAsync() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    const int sampleRows = sampleVerifyRowsInput_->value();
    const auto planSnap = buildTaskSnapshotFromUi();

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    auto verOut = std::make_shared<quesail::PostMigrationVerification>();
    QPointer<DataTransferPane> guarded(this);
    const auto tracked = quesail::ui::trackBackgroundTask(this, buildBackgroundTaskSpec(QStringLiteral("迁移结果校验"), srcProfile->name + QStringLiteral(" → ") + dstProfile->name), cancel);
    auto *thread = QThread::create([src = *srcProfile, dst = *dstProfile, planSnap, sampleRows, cancel, verOut] {
        try { *verOut = quesail::runPostMigrationVerification(src, dst, planSnap, sampleRows, cancel); }
        catch (const std::exception &) {} catch (...) {}
    });
    activeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, guarded, tracked, verOut, cancel] {
        tracked->finish({QStringLiteral("迁移校验完成"), {}, {}, {}, cancel->load(), {}});
        if (!guarded) return;
        setTaskBusy(false); activeCancel_.reset(); activeThread_.clear();
        lastReport_.verification = *verOut; populateVerificationTables(*verOut);
        syncCurrentTaskSnapshot(); persistCurrentTask(); updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::populateVerificationTables(const quesail::PostMigrationVerification &ver) {
    verifyObjectCountModel_->setDataFromVerification(ver);
    verifyRowCountModel_->setDataFromVerification(ver);
    verifyRoutineModel_->setDataFromVerification(ver);
    verifySampleModel_->setDataFromVerification(ver);
    if (verifyFkModel_)
        verifyFkModel_->setDataFromVerification(ver);

    if (verifySampleTable_) {
        if (!ver.sampledDiffs.isEmpty()) {
            int firstMismatch = 0;
            for (int i = 0; i < ver.sampledDiffs.size(); ++i) {
                if (ver.sampledDiffs[i].mismatchedRows > 0) {
                    firstMismatch = i;
                    break;
                }
            }
            verifySampleTable_->selectRow(firstMismatch);
        } else {
            verifySampleTable_->clearSelection();
        }
    }
    onSampleDiffSelected();
}

void DataTransferPane::onSampleDiffSelected() {
    if (!verifySampleDetailView_)
        return;
    const auto idx = verifySampleTable_ ? verifySampleTable_->currentIndex() : QModelIndex{};
    const int row = idx.isValid() ? idx.row() : -1;
    const auto *diffPtr = (verifySampleModel_ && row >= 0) ? verifySampleModel_->sampleDiffAtRow(row) : nullptr;
    if (!diffPtr) {
        verifySampleDetailView_->clear();
        updateActionStates();
        return;
    }
    const QString reportText = quesail::exportSampledDataDiffReport(
        currentPlan_, lastReport_.verification.sampledDiffs, row, buildFailedExportContext());
    verifySampleDetailView_->setPlainText(reportText);
    updateActionStates();
}

void DataTransferPane::copySelectedSampleDiff() {
    if (!verifySampleDetailView_)
        return;
    const QString text = verifySampleDetailView_->toPlainText().trimmed();
    if (!text.isEmpty())
        QApplication::clipboard()->setText(text);
}

void DataTransferPane::exportSampleDiffReportFile(bool onlySelected) {
    const auto &diffs = lastReport_.verification.sampledDiffs;
    if (diffs.isEmpty()) {
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("导出抽样差异报告"), QStringLiteral("当前没有可导出的抽样比对数据。"));
        return;
    }
    int filterIdx = -1;
    QString defaultBase = QStringLiteral("抽样数据比对差异_全部");
    QString dialogTitle = QStringLiteral("导出全部抽样差异");
    if (onlySelected) {
        const auto idx = verifySampleTable_ ? verifySampleTable_->currentIndex() : QModelIndex{};
        if (!idx.isValid() || idx.row() < 0 || idx.row() >= diffs.size()) {
            quesail::ui::MessageDialog::information(
                this, QStringLiteral("导出当前表差异"), QStringLiteral("请先在抽样数据比对表中选择一张表。"));
            return;
        }
        filterIdx = idx.row();
        QString cleanTable = diffs[filterIdx].tableName.isEmpty() ? QStringLiteral("table") : diffs[filterIdx].tableName;
        cleanTable.replace(QLatin1Char('/'), QLatin1Char('_')).replace(QLatin1Char(':'), QLatin1Char('_'));
        defaultBase = quesail::trText(QStringLiteral("抽样数据差异_%1")).arg(cleanTable);
        dialogTitle = QStringLiteral("导出当前表差异");
    }

    const QString reportText = quesail::exportSampledDataDiffReport(
        currentPlan_, diffs, filterIdx, buildFailedExportContext());
    if (reportText.trimmed().isEmpty()) {
        quesail::ui::MessageDialog::information(
            this, dialogTitle, QStringLiteral("当前没有可导出的抽样差异内容。"));
        return;
    }

    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, dialogTitle, ctx, defaultBase, QStringLiteral("诊断文本 (*.txt);;Markdown (*.md)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    const QByteArray bytes = reportText.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), file.errorString());
        return;
    }
    quesail::ui::MessageDialog::information(
        this, QStringLiteral("导出成功"), quesail::trText(QStringLiteral("抽样差异详情、字段类型与核对 SQL 已导出至：\n%1")).arg(path));
}


void DataTransferPane::applyReportFilters() {
    reportModel_->setFilters(reportKindFilter_->currentData().toString(),
                             reportStatusFilter_->currentData().toString(),
                             reportSearchInput_->text());
}

void DataTransferPane::exportMigrationHtmlReport() {
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出跨库迁移分析报告 HTML"), ctx,
        QStringLiteral("迁移分析报告"), QStringLiteral("HTML 报告 (*.html)"));
    if (path.isEmpty())
        return;

    ensureOfflineAiSummaryOnReport();
    const QString html = quesail::renderMigrationReportHtml(lastReport_);
    QSaveFile file(path);
    const QByteArray bytes = html.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出报告失败"), file.errorString());
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出报告成功"),
                                            quesail::trText(QStringLiteral("迁移分析 HTML 报告已导出至：\n%1")).arg(path));
}

void DataTransferPane::exportMigrationPdfReport() {
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出跨库迁移总结报告 PDF"), ctx,
        QStringLiteral("迁移报告"), QStringLiteral("PDF 文档 (*.pdf)"));
    if (path.isEmpty())
        return;

    ensureOfflineAiSummaryOnReport();
    const QString html = quesail::renderMigrationReportHtml(lastReport_);
    QString err;
    if (!quesail::ui::exportHtmlReportToPdf(html, path, QStringLiteral("跨库迁移任务报告"), &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出报告失败"), err);
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出报告成功"),
                                            quesail::trText(QStringLiteral("迁移报告已导出至：\n%1")).arg(path));
}

void DataTransferPane::exportMigrationDocxReport() {
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出跨库迁移总结报告 Word"), ctx,
        QStringLiteral("迁移报告"), QStringLiteral("Word 文档 (*.docx)"));
    if (path.isEmpty())
        return;

    ensureOfflineAiSummaryOnReport();
    const QString html = quesail::renderMigrationReportHtml(lastReport_);
    QString err;
    if (!quesail::ui::exportHtmlReportToDocx(html, path, QStringLiteral("跨库迁移任务报告"), &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出 Word 报告失败"), err);
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出报告成功"),
                                            quesail::trText(QStringLiteral("迁移 Word 报告已导出至：\n%1")).arg(path));
}

void DataTransferPane::exportMigrationCsvReport() {
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出迁移对象明细 CSV"), ctx,
        QStringLiteral("迁移明细"), QStringLiteral("CSV 文件 (*.csv)"));
    if (path.isEmpty())
        return;

    QString err;
    if (!quesail::exportMigrationReportCsv(lastReport_, path, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出 CSV 失败"), err);
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出 CSV 成功"),
                                            quesail::trText(QStringLiteral("迁移明细已导出至：\n%1")).arg(path));
}

// ============================================================================
// Runtime Helpers
// ============================================================================
void DataTransferPane::setTaskBusy(bool busy) {
    busy_ = busy;
    if (copilotPanel_)
        copilotPanel_->setBusy(busy_ || externalBusy_);
    updateActionStates();
}

QString DataTransferPane::workspaceDataDirectory() const {
    return dataDirectory_.trimmed().isEmpty()
               ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
               : dataDirectory_.trimmed();
}

QString DataTransferPane::taskDirectory() const {
    return QDir(workspaceDataDirectory()).filePath(QStringLiteral("migration-tasks"));
}

bool DataTransferPane::isTaskArchived() const { return currentTask_.status == quesail::MigrationTaskStatus::Archived; }
bool DataTransferPane::isAiAssistEnabled() const { return enableAiAssistCheck_ && enableAiAssistCheck_->isChecked(); }
void DataTransferPane::applyAiAssistEnabledToUi(bool enabled) {
    if (copilotPanel_) copilotPanel_->setVisible(enabled);
    if (toggleCopilotButton_) { QSignalBlocker b(toggleCopilotButton_); toggleCopilotButton_->setChecked(enabled); }
    if (aiPanel_) aiPanel_->setVisible(enabled);
    if (toggleAiPanelButton_) toggleAiPanelButton_->setText(enabled ? QStringLiteral("折叠 AI 面板") : QStringLiteral("展开 AI 面板"));
}

void DataTransferPane::updateTaskStatusBadge() {
    if (taskTitleLabel_)
        taskTitleLabel_->setText(currentTask_.title.trimmed().isEmpty() ? currentTask_.taskId : currentTask_.title.trimmed());
    if (!taskStatusBadge_) return;
    applyBadgeStyle(taskStatusBadge_, quesail::migrationTaskStatusLabel(currentTask_.status), taskStatusBadgeKind(currentTask_.status));
}

quesail::ColumnLengthPolicy DataTransferPane::currentLengthPolicyFromUi() const {
    quesail::ColumnLengthPolicy policy = currentTask_.lengthPolicy;
    if (lengthMultiplierSelect_) {
        const double mult = lengthMultiplierSelect_->currentData().toDouble();
        policy.charLengthMultiplier = mult > 0.0 ? mult : 1.0;
    }
    if (promoteOverLimitCheck_)
        policy.promoteOverLimitToText = promoteOverLimitCheck_->isChecked();
    if (widenCharToVarcharCheck_)
        policy.widenCharToVarchar = widenCharToVarcharCheck_->isChecked();
    return policy;
}

quesail::IdentifierCasePolicy DataTransferPane::currentIdentifierCasePolicyFromUi() const {
    if (!identifierCaseSelect_)
        return quesail::IdentifierCasePolicy::Preserve;
    return static_cast<quesail::IdentifierCasePolicy>(identifierCaseSelect_->currentData().toInt());
}

bool DataTransferPane::currentCaseSensitiveMatchingFromUi() const { return caseSensitiveCheck_ && caseSensitiveCheck_->isChecked(); }
bool DataTransferPane::currentEmulateSequencesFromUi() const { return emulateSequencesCheck_ && emulateSequencesCheck_->isChecked(); }

quesail::MigrationExecutionOptions DataTransferPane::buildExecutionOptionsFromUi() const {
    quesail::MigrationExecutionOptions opts;
    opts.batchSize = batchSizeInput_ ? batchSizeInput_->value() : 5000;
    opts.workerThreads = workerThreadsInput_ ? workerThreadsInput_->value() : 4;
    opts.indexOverheadFactor = indexOverheadSpin_ ? indexOverheadSpin_->value() : 1.3;
    opts.transactionPerChunk = chunkTxCheck_ ? chunkTxCheck_->isChecked() : true;
    opts.continueOnError = continueOnErrorCheck_ ? continueOnErrorCheck_->isChecked() : true;
    opts.splitTableConstraints = splitConstraintsCheck_ ? splitConstraintsCheck_->isChecked() : true;
    opts.disableTriggersDuringDataLoad = disableTriggersCheck_ ? disableTriggersCheck_->isChecked() : true;
    opts.identifierCasePolicy = currentIdentifierCasePolicyFromUi();
    opts.caseSensitiveMatching = currentCaseSensitiveMatchingFromUi();
    opts.emulateSequencesWithTable = currentEmulateSequencesFromUi();
    opts.maxRowsPerSecond = rateRowsInput_ ? rateRowsInput_->value() : 0;
    opts.maxBytesPerSecond = rateMbInput_ ? static_cast<qint64>(rateMbInput_->value()) * 1024 * 1024 : 0;
    opts.autoCreateTargetSchema = true;
    opts.sampleVerifyRows = sampleVerifyRowsInput_ ? sampleVerifyRowsInput_->value() : 20;
    opts.lengthPolicy = currentLengthPolicyFromUi();
    opts.checkpointDir = checkpointDirectory();
    opts.notifyWebhookUrl = webhookUrlInput_ ? webhookUrlInput_->text().trimmed() : QString{};
    opts.notifyOnComplete = notifyCompleteCheck_ && notifyCompleteCheck_->isChecked();
    opts.notifyOnFailure = notifyFailureCheck_ && notifyFailureCheck_->isChecked();
    opts.notifyOnPause = notifyPauseCheck_ && notifyPauseCheck_->isChecked();
    opts.enableAiAssist = isAiAssistEnabled();
    return opts;
}

void DataTransferPane::syncCurrentTaskSnapshot() {
    if (currentTask_.taskId.trimmed().isEmpty())
        currentTask_.taskId = generateUniqueTaskId(savedTasks_);
    if (currentTask_.createdAt.isEmpty())
        currentTask_.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    currentTask_.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    if (srcOpt) {
        currentTask_.sourceProfileId = srcOpt->id;
        currentTask_.sourceName = srcOpt->name.isEmpty() ? srcOpt->database : srcOpt->name;
        currentTask_.sourceDriver = srcOpt->driver;
    }
    if (dstOpt) {
        currentTask_.targetProfileId = dstOpt->id;
        currentTask_.targetName = dstOpt->name.isEmpty() ? dstOpt->database : dstOpt->name;
        currentTask_.targetDriver = dstOpt->driver;
    }
    const QStringList schemas = selectedSourceSchemas();
    if (!schemas.isEmpty())
        currentTask_.sourceSchemas = schemas;
    const QString dstSchema = selectedTargetSchema();
    if (!dstSchema.isEmpty())
        currentTask_.targetSchema = dstSchema;

    if (currentTask_.title.trimmed().isEmpty()) {
        const QString baseTitle = (!currentTask_.sourceName.isEmpty() || !currentTask_.targetName.isEmpty())
                                      ? QStringLiteral("%1 -> %2")
                                            .arg(currentTask_.sourceName.isEmpty() ? QStringLiteral("源库") : currentTask_.sourceName,
                                                 currentTask_.targetName.isEmpty() ? QStringLiteral("目标库") : currentTask_.targetName)
                                      : QStringLiteral("迁移任务");
        currentTask_.title = quesail::generateUniqueMigrationTaskTitle(taskDirectory(), baseTitle);
    }

    currentTask_.sourcePortrait = currentPortrait_;
    currentTask_.targetPortrait = currentTargetPortrait_;
    currentTask_.preChecks = currentPreChecks_;
    currentTask_.lengthPolicy = currentLengthPolicyFromUi();
    currentTask_.options = buildExecutionOptionsFromUi();
    currentTask_.report = lastReport_;
    currentTask_.logs = currentTaskLogs_;

    if (currentTask_.steps.isEmpty())
        currentTask_.steps = quesail::defaultMigrationTaskSteps();
    for (auto &step : currentTask_.steps) {
        if (step.id == QLatin1String("S1")) {
            if (currentPortrait_.databaseKind != quesail::DatabaseKind::Unknown)
                step.status = QStringLiteral("completed");
        } else if (step.id == QLatin1String("S2")) {
            if (currentTargetPortrait_.databaseKind != quesail::DatabaseKind::Unknown)
                step.status = QStringLiteral("completed");
        } else if (step.id == QLatin1String("S3")) {
            if (!currentPreChecks_.isEmpty()) {
                bool hasBlocker = false;
                for (const auto &chk : currentPreChecks_) {
                    if (chk.severity == quesail::PreCheckSeverity::Blocker && !chk.userOverridden) {
                        hasBlocker = true;
                        break;
                    }
                }
                step.status = hasBlocker ? QStringLiteral("failed") : QStringLiteral("completed");
            }
        } else if (step.id == QLatin1String("S4") || step.id == QLatin1String("S5") ||
                   step.id == QLatin1String("S6") || step.id == QLatin1String("S7")) {
            if (lastReport_.stepElapsedMs.contains(step.id)) {
                step.elapsedMs = lastReport_.stepElapsedMs.value(step.id);
                step.status = lastReport_.paused ? QStringLiteral("paused") : QStringLiteral("completed");
            }
        } else if (step.id == QLatin1String("S8")) {
            if (!lastReport_.objects.isEmpty()) {
                step.elapsedMs = lastReport_.elapsedMs;
                step.status = lastReport_.paused ? QStringLiteral("paused") : QStringLiteral("completed");
            }
        }
    }
}

void DataTransferPane::persistCurrentTask() {
    QString saveErr;
    if (!quesail::saveMigrationTask(taskDirectory(), currentTask_, &saveErr)) {
        if (saveErr.contains(QStringLiteral("已存在")) && !currentTask_.title.trimmed().isEmpty()) {
            currentTask_.title = quesail::generateUniqueMigrationTaskTitle(taskDirectory(), currentTask_.title);
            quesail::saveMigrationTask(taskDirectory(), currentTask_, &saveErr);
        }
    }
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    saveCurrentTaskMemory();
    refreshTaskListTable();
}

void DataTransferPane::loadOrInitTaskMemory() {
    const QString id = currentTask_.taskId.trimmed();
    if (id.isEmpty() || !quesail::loadMigrationMemory(taskDirectory(), id, currentMemory_)) {
        currentMemory_ = quesail::MigrationTaskMemory{};
        currentMemory_.taskId = id;
        currentMemory_.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
        currentMemory_.maxAutoRetryRounds = 2;
    }
    quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
    quesail::loadMigrationKnowledgeBase(workspaceDataDirectory(), knowledgeBase_);
    if (currentTask_.status == quesail::MigrationTaskStatus::Archived) {
        currentMemory_.archivedReadOnly = true;
    } else if (currentMemory_.l1Facts.sourceDriver != quesail::DatabaseKind::Unknown &&
               currentMemory_.l1Facts.targetDriver != quesail::DatabaseKind::Unknown) {
        quesail::mountKnowledgeBaseRulesIntoTaskMemory(
            currentMemory_, knowledgeBase_,
            currentMemory_.l1Facts.sourceDriver,
            currentMemory_.l1Facts.targetDriver);
    }
    if (copilotPanel_) {
        copilotPanel_->setKnowledgeBase(knowledgeBase_);
        copilotPanel_->setMemory(currentMemory_);
    }
}

void DataTransferPane::saveCurrentTaskMemory() {
    if (currentMemory_.taskId.trimmed().isEmpty())
        currentMemory_.taskId = currentTask_.taskId.trimmed();
    if (!currentMemory_.taskId.trimmed().isEmpty())
        quesail::saveMigrationMemory(taskDirectory(), currentMemory_);
    if (copilotPanel_)
        copilotPanel_->setMemory(currentMemory_);
}

std::optional<quesail::ConnectionProfile> DataTransferPane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

std::optional<quesail::ConnectionProfile> DataTransferPane::authenticateProfile(const QString &profileId) {
    if (authenticate_) {
        if (auto auth = authenticate_(profileId))
            return auth;
        return std::nullopt;
    }
    return findProfile(profileId);
}

QString DataTransferPane::currentProfileId(Side side) const {
    auto *combo = (side == Side::Source) ? sourceConnSelect_ : targetConnSelect_;
    return combo ? combo->currentData().toString() : QString{};
}

QString DataTransferPane::checkpointDirectory() const {
    const QString base = dataDirectory_.trimmed().isEmpty()
                             ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                             : dataDirectory_;
    return QDir(base).filePath(QStringLiteral("migration-checkpoints"));
}

quesail::MigrationTaskPlan DataTransferPane::buildTaskSnapshotFromUi() const {
    quesail::MigrationTaskPlan plan = currentPlan_;
    if (!currentTask_.taskId.trimmed().isEmpty()) {
        plan.taskId = currentTask_.taskId;
    } else if (plan.taskId.isEmpty()) {
        plan.taskId = QStringLiteral("mig_%1")
                          .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss")));
    }
    plan.sourceProfileId = currentProfileId(Side::Source);
    plan.targetProfileId = currentProfileId(Side::Target);
    plan.sourceSchemas = selectedSourceSchemas();
    plan.targetSchema = selectedTargetSchema();
    plan.selectionMode = static_cast<quesail::ObjectSelectionMode>(selectionModeSelect_->currentData().toInt());
    plan.objectConflict = static_cast<quesail::ObjectConflictPolicy>(objectConflictSelect_->currentData().toInt());
    plan.dataConflict = static_cast<quesail::DataConflictPolicy>(dataConflictSelect_->currentData().toInt());
    plan.identifierCasePolicy = currentIdentifierCasePolicyFromUi();
    plan.caseSensitiveMatching = currentCaseSensitiveMatchingFromUi();
    plan.emulateSequencesWithTable = currentEmulateSequencesFromUi();
    return plan;
}

void DataTransferPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        if (portraitTableModel_ && portraitFilterSelect_) refreshPortraitView();
        for (auto *view : findChildren<QAbstractItemView *>()) {
            if (!view) continue;
            if (auto *tv = qobject_cast<QTableView *>(view)) {
                const int maxW = tv->property("_adaptiveMaxColWidth").toInt(), minW = tv->property("_adaptiveMinColWidth").toInt();
                if (maxW > 0) autoFitMigrationTableColumns(tv, maxW, minW > 0 ? minW : 56);
                if (auto *hh = tv->horizontalHeader(); hh && hh->viewport()) hh->viewport()->update();
            }
            if (view->viewport()) view->viewport()->update();
        }
    }
}

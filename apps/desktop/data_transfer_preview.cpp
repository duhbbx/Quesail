#include "data_transfer_internal.hpp"

using namespace quesail::desktop::data_transfer_detail;

void DataTransferPane::refreshPreviewObjectList() {
    const QString category = previewFilterSelect_->currentData().toString();
    previewObjectModel_->setPlan(&currentPlan_);
    previewObjectModel_->setFilters({}, {}, {}, true, category);

    int targetRow = -1;
    if (!activePreviewObjectKey_.isEmpty())
        targetRow = previewObjectModel_->visibleRowForKey(activePreviewObjectKey_);
    if (targetRow < 0 && previewObjectModel_->rowCount() > 0)
        targetRow = 0;

    if (targetRow >= 0) {
        previewObjectListView_->selectRow(targetRow);
        const QString key = previewObjectModel_->entryKeyAtVisibleRow(targetRow);
        if (!key.isEmpty())
            activePreviewObjectKey_ = key;
    } else {
        activePreviewObjectKey_.clear();
    }
    refreshSqlAndDiffPreview();
}

void DataTransferPane::selectPreviewObjectByKey(const QString &objectKey) {
    const int row = previewObjectModel_->visibleRowForKey(objectKey);
    if (row >= 0) {
        previewObjectListView_->selectRow(row);
        activePreviewObjectKey_ = objectKey;
        refreshSqlAndDiffPreview();
    }
}

void DataTransferPane::refreshSqlAndDiffPreview() {
    QScopedValueRollback<bool> guard(updatingDdlProgrammatically_, true);
    QSignalBlocker blockTarget(targetDdlEditor_);
    syncAiPanelForActiveObject();

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    const auto srcDialect = srcOpt ? highlightDialectForDriver(srcOpt->driver)
                                   : quesail::sql::compiler::Dialect::PostgreSQL;
    const auto dstDialect = dstOpt ? highlightDialectForDriver(dstOpt->driver)
                                   : quesail::sql::compiler::Dialect::PostgreSQL;

    const QString effTargetSchema = !currentPlan_.targetSchema.trimmed().isEmpty()
                                        ? currentPlan_.targetSchema.trimmed()
                                        : (targetSchemaSelect_ ? targetSchemaSelect_->currentData().toString().trimmed()
                                                               : QString{});
    sourceDdlEditor_->setHighlightDialect(srcDialect);
    if (dstOpt) {
        targetDdlEditor_->setDiagnosticContext(
            dstOpt->driver, quesail::metadataDatabase(*dstOpt, dstOpt->database),
            effTargetSchema, false, quesail::compilerServerVersions(*dstOpt));
    } else {
        targetDdlEditor_->setHighlightDialect(dstDialect);
    }
    if (splitDdlEditor_)
        splitDdlEditor_->setHighlightDialect(dstDialect);
    previewSelectEditor_->setHighlightDialect(srcDialect);
    previewInsertEditor_->setHighlightDialect(dstDialect);

    if (srcOpt && dstOpt) {
        applyBadgeStyle(previewDialectBadge_,
                        QStringLiteral("%1 → %2")
                            .arg(quesail::databaseKindName(srcOpt->driver),
                                 quesail::databaseKindName(dstOpt->driver)),
                        QStringLiteral("dev"));
    } else {
        applyBadgeStyle(previewDialectBadge_, QStringLiteral("方言待定"), QStringLiteral("neutral"));
    }

    auto applyBadgeForConversionStatus = [this](quesail::DdlConversionStatus st) {
        QString statusKind = QStringLiteral("success");
        switch (st) {
        case quesail::DdlConversionStatus::AutoSuccess:
            statusKind = QStringLiteral("success");
            break;
        case quesail::DdlConversionStatus::Warning:
        case quesail::DdlConversionStatus::Degradable:
        case quesail::DdlConversionStatus::Skippable:
            statusKind = QStringLiteral("warning");
            break;
        case quesail::DdlConversionStatus::ManualRequired:
            statusKind = QStringLiteral("danger");
            break;
        case quesail::DdlConversionStatus::ManuallyEdited:
            statusKind = QStringLiteral("staging");
            break;
        }
        applyBadgeStyle(previewStatusBadge_, quesail::ddlConversionStatusLabel(st), statusKind);
    };

    if (applyDegradedButton_)
        applyDegradedButton_->setVisible(false);
    targetDdlEditor_->setPlaceholderText({});

    quesail::MigrationObjectPlan *parentTable = nullptr;
    if (auto *sub = findSubObjectPlanMutable(currentPlan_, activePreviewObjectKey_, &parentTable)) {
        const bool isSkippableOrDegradable =
            (sub->conversionStatus == quesail::DdlConversionStatus::Skippable ||
             sub->conversionStatus == quesail::DdlConversionStatus::Degradable) &&
            !sub->manuallyEdited;
        if (previewNotesView_) {
            if (isSkippableOrDegradable) {
                const QString category = sub->incompatibilityCategory.trimmed().isEmpty()
                                             ? QStringLiteral("物理存储能力不兼容")
                                             : sub->incompatibilityCategory.trimmed();
                const QString typeText = sub->storageTypeLabel.trimmed().isEmpty()
                                             ? quesail::migrationObjectKindLabel(sub->kind)
                                             : sub->storageTypeLabel.trimmed();
                const QString reasonText = sub->incompatibilityReason.trimmed().isEmpty()
                                               ? sub->conversionNotes.join(QStringLiteral("；"))
                                               : sub->incompatibilityReason.trimmed();
                QStringList card;
                card << QStringLiteral("🟡 %1 · %2")
                            .arg(sub->conversionStatus == quesail::DdlConversionStatus::Skippable
                                     ? QStringLiteral("将跳过")
                                     : QStringLiteral("可降级，默认跳过"),
                                 category)
                     << quesail::trText(QStringLiteral("对象：%1")).arg(sub->name)
                     << quesail::trText(QStringLiteral("类型：%1")).arg(typeText)
                     << quesail::trText(QStringLiteral("原因：%1")).arg(reasonText);
                if (!sub->migrationImpact.trimmed().isEmpty())
                    card << quesail::trText(QStringLiteral("影响：%1")).arg(sub->migrationImpact.trimmed());
                if (!sub->migrationRecommendation.trimmed().isEmpty())
                    card << quesail::trText(QStringLiteral("建议：%1")).arg(sub->migrationRecommendation.trimmed());
                if (sub->conversionStatus == quesail::DdlConversionStatus::Degradable &&
                    !sub->degradedDdl.trimmed().isEmpty()) {
                    card << quesail::trText(QStringLiteral("可选降级方案：\n%1")).arg(sub->degradedDdl.trimmed());
                }
                const auto summary = quesail::semanticAuditSummary(sub->semanticAudit);
                if (!summary.isEmpty())
                    card << summary;
                previewNotesView_->setMaximumHeight(160);
                previewNotesView_->setPlainText(card.join(QLatin1Char('\n')));
                previewNotesView_->show();
            } else if (sub->conversionNotes.isEmpty()) {
                previewNotesView_->setMaximumHeight(58);
                previewNotesView_->clear();
                previewNotesView_->hide();
            } else {
                previewNotesView_->setMaximumHeight(76);
                previewNotesView_->setPlainText(quesail::trText(QStringLiteral("转换说明 / 告警原因：\n%1"))
                                                    .arg(sub->conversionNotes.join(QStringLiteral("\n"))));
                previewNotesView_->show();
            }
        }
        if (applyDegradedButton_)
            applyDegradedButton_->setVisible(!sub->degradedDdl.trimmed().isEmpty() && !sub->manuallyEdited);
        const QString srcDdl = sub->sourceDdl;
        const QString dstDdl = sub->activeTargetDdl();
        sourceDdlEditor_->setPlainText(truncateBounded(srcDdl, kMaxDdlPreviewChars));
        targetDdlEditor_->setPlainText(truncateBounded(dstDdl, kMaxDdlPreviewChars));
        targetDdlEditor_->setReadOnly(isTaskArchived());
        if (sub->conversionStatus == quesail::DdlConversionStatus::Skippable && !sub->manuallyEdited) {
            targetDdlEditor_->setPlaceholderText(
                QStringLiteral("可跳过对象（无目标 DDL，执行时将自动跳过并记录警告；请勿填入纯注释）"));
        } else if (sub->conversionStatus == quesail::DdlConversionStatus::Degradable && !sub->manuallyEdited) {
            targetDdlEditor_->setPlaceholderText(
                QStringLiteral("可降级对象（未确认采用降级方案前将跳过执行；可点击上方「采用降级方案」确认）"));
        }

        applyDiffHighlightsToEditors(quesail::computeDdlLineDiff(srcDdl, dstDdl));

        if (splitDdlEditor_) {
            const QString parentName = parentTable ? (parentTable->schema.isEmpty()
                                                          ? parentTable->name
                                                          : QStringLiteral("%1.%2").arg(parentTable->schema, parentTable->name))
                                                   : QString{};
            splitDdlEditor_->setPlainText(truncateBounded(
                quesail::trText(QStringLiteral("-- 阶段 4：外键约束与二级索引 (S6)\n-- 所属表：%1 · 对象：%2 (%3)\n%4"))
                    .arg(parentName, sub->name, quesail::migrationObjectKindLabel(sub->kind), dstDdl),
                kMaxDdlPreviewChars));
        }
        previewSelectEditor_->setPlainText(QStringLiteral("-- 当前选中为第 4 阶段（外键约束与二级索引），数据抽取 SQL 请查看第 3 阶段（表数据）"));
        previewInsertEditor_->setPlainText({});
        mappingModel_->setObjectPlan(nullptr, nullptr);
        applyBadgeForConversionStatus(sub->conversionStatus);
        return;
    }

    if (previewNotesView_)
        previewNotesView_->setMaximumHeight(58);
    if (auto *dataTable = findTablePlanForDataKey(currentPlan_, activePreviewObjectKey_)) {
        QStringList dataNotes;
        if (!dataTable->whereFilter.trimmed().isEmpty())
            dataNotes << quesail::trText(QStringLiteral("WHERE 过滤：%1")).arg(dataTable->whereFilter.trimmed());
        if (!dataTable->splitColumn.trimmed().isEmpty())
            dataNotes << quesail::trText(QStringLiteral("分片列：%1（%2 段）")).arg(dataTable->splitColumn.trimmed()).arg(dataTable->splitChunkCount);
        if (previewNotesView_) {
            if (dataNotes.isEmpty()) {
                previewNotesView_->clear();
                previewNotesView_->hide();
            } else {
                previewNotesView_->setPlainText(quesail::trText(QStringLiteral("数据迁移配置说明：\n%1")).arg(dataNotes.join(QStringLiteral("\n"))));
                previewNotesView_->show();
            }
        }
        QString srcSql = dataTable->previewSelectSql;
        QString dstSql = dataTable->previewInsertSql;
        if (srcOpt && dstOpt) {
            const auto pair = quesail::buildTableDataSqlPreview(*srcOpt, *dstOpt, *dataTable, currentPlan_.dataConflict);
            dataTable->previewSelectSql = pair.first;
            dataTable->previewInsertSql = pair.second;
            srcSql = pair.first;
            dstSql = pair.second;
        }
        sourceDdlEditor_->setPlainText(truncateBounded(srcSql, kMaxDdlPreviewChars));
        targetDdlEditor_->setPlainText(truncateBounded(dstSql, kMaxDdlPreviewChars));
        targetDdlEditor_->setReadOnly(true);
        applyDiffHighlightsToEditors(quesail::computeDdlLineDiff(srcSql, dstSql));

        if (splitDdlEditor_) {
            splitDdlEditor_->setPlainText(truncateBounded(
                quesail::trText(QStringLiteral("-- 阶段 3：表数据批量迁移 (S5)\n-- 抽取 SQL：\n%1\n\n-- 写入 SQL：\n%2"))
                    .arg(srcSql, dstSql),
                kMaxDdlPreviewChars));
        }
        previewSelectEditor_->setPlainText(srcSql);
        previewInsertEditor_->setPlainText(dstSql);
        mappingModel_->setObjectPlan(dataTable, dstOpt ? &(*dstOpt) : nullptr);
        applyBadgeStyle(previewStatusBadge_, QStringLiteral("数据模板就绪"), QStringLiteral("success"));
        return;
    }

    auto *obj = findObjectPlanMutable(currentPlan_, activePreviewObjectKey_);
    if (!obj) {
        sourceDdlEditor_->setPlainText({});
        targetDdlEditor_->setPlainText({});
        sourceDdlEditor_->setDiffLineHighlights({});
        targetDdlEditor_->setDiffLineHighlights({});
        if (splitDdlEditor_)
            splitDdlEditor_->setPlainText({});
        previewSelectEditor_->setPlainText({});
        previewInsertEditor_->setPlainText({});
        mappingModel_->setObjectPlan(nullptr, nullptr);
        if (previewNotesView_) {
            previewNotesView_->clear();
            previewNotesView_->hide();
        }
        applyBadgeStyle(previewStatusBadge_, QStringLiteral("未选择对象"), QStringLiteral("neutral"));
        return;
    }

    if (previewNotesView_) {
        auto previewNotes = obj->conversionNotes;
        const auto summary = quesail::semanticAuditSummary(obj->semanticAudit);
        if (!summary.isEmpty())
            previewNotes << summary;
        if (previewNotes.isEmpty()) {
            previewNotesView_->clear();
            previewNotesView_->hide();
        } else {
            previewNotesView_->setPlainText(quesail::trText(QStringLiteral("转换说明 / 告警原因：\n%1"))
                                                .arg(previewNotes.join(QStringLiteral("\n"))));
            previewNotesView_->show();
        }
    }

    const QString srcDdl = obj->sourceDdl;
    const QString dstDdl = displayTargetDdlForObject(*obj);

    sourceDdlEditor_->setPlainText(truncateBounded(srcDdl, kMaxDdlPreviewChars));
    targetDdlEditor_->setPlainText(truncateBounded(dstDdl, kMaxDdlPreviewChars));
    targetDdlEditor_->setReadOnly(isTaskArchived());

    const auto diff = quesail::computeDdlLineDiff(srcDdl, dstDdl);
    applyDiffHighlightsToEditors(diff);

    if (splitDdlEditor_) {
        if (obj->kind == quesail::MigrationObjectKind::Table) {
            QStringList sections;
            sections << quesail::trText(QStringLiteral("-- S4-a 基础表结构\n%1"))
                            .arg(obj->splitDdl.baseTableSql.trimmed().isEmpty()
                                     ? QStringLiteral("-- (无)")
                                     : obj->splitDdl.baseTableSql.trimmed());
            sections << quesail::trText(QStringLiteral("-- S4-b 主键\n%1"))
                            .arg(obj->splitDdl.primaryKeySql.trimmed().isEmpty()
                                     ? QStringLiteral("-- (内联主键或无主键)")
                                     : obj->splitDdl.primaryKeySql.trimmed());
            QStringList s6Parts;
            if (!obj->splitDdl.uniqueIndexSqls.isEmpty())
                s6Parts << quesail::trText(QStringLiteral("-- 唯一索引\n%1;")).arg(obj->splitDdl.uniqueIndexSqls.join(QStringLiteral(";\n")));
            if (!obj->splitDdl.normalIndexSqls.isEmpty())
                s6Parts << quesail::trText(QStringLiteral("-- 普通索引\n%1;")).arg(obj->splitDdl.normalIndexSqls.join(QStringLiteral(";\n")));
            if (!obj->splitDdl.constraintSqls.isEmpty())
                s6Parts << quesail::trText(QStringLiteral("-- CHECK / UNIQUE 约束\n%1;")).arg(obj->splitDdl.constraintSqls.join(QStringLiteral(";\n")));
            if (!obj->splitDdl.foreignKeySqls.isEmpty())
                s6Parts << quesail::trText(QStringLiteral("-- 外键约束\n%1;")).arg(obj->splitDdl.foreignKeySqls.join(QStringLiteral(";\n")));
            sections << quesail::trText(QStringLiteral("-- S6 索引 / 约束 / 外键\n%1"))
                            .arg(s6Parts.isEmpty() ? QStringLiteral("-- (无)") : s6Parts.join(QStringLiteral("\n\n")));
            splitDdlEditor_->setPlainText(truncateBounded(sections.join(QStringLiteral("\n\n")), kMaxDdlPreviewChars));
        } else {
            splitDdlEditor_->setPlainText(quesail::trText(QStringLiteral("-- 仅表对象支持 S4/S6 拆分 DDL\n%1")).arg(dstDdl));
        }
    }

    if (obj->kind == quesail::MigrationObjectKind::Table && srcOpt && dstOpt) {
        const auto pair = quesail::buildTableDataSqlPreview(*srcOpt, *dstOpt, *obj, currentPlan_.dataConflict);
        obj->previewSelectSql = pair.first;
        obj->previewInsertSql = pair.second;
        previewSelectEditor_->setPlainText(pair.first);
        previewInsertEditor_->setPlainText(pair.second);
        mappingModel_->setObjectPlan(obj, dstOpt ? &(*dstOpt) : nullptr);
    } else {
        previewSelectEditor_->setPlainText(QStringLiteral("-- 仅表对象支持数据抽取与写入 SQL 预览"));
        previewInsertEditor_->setPlainText({});
        mappingModel_->setObjectPlan(nullptr, nullptr);
    }

    applyBadgeForConversionStatus(obj->conversionStatus);
}

void DataTransferPane::applyDiffHighlightsToEditors(const QVector<quesail::DdlDiffLine> &diff) {
    const auto &colors = quesail::activeThemeSpec().colors;
    const qreal tintStrength = quesail::ui::currentThemeMode() == quesail::ui::ThemeMode::Dark ? 0.24 : 0.16;
    auto blendHighlight = [tintStrength](const QString &baseHex, const QString &tintHex) {
        const QColor base(baseHex);
        const QColor tint(tintHex);
        return QColor::fromRgbF(
            base.redF() * (1.0 - tintStrength) + tint.redF() * tintStrength,
            base.greenF() * (1.0 - tintStrength) + tint.greenF() * tintStrength,
            base.blueF() * (1.0 - tintStrength) + tint.blueF() * tintStrength);
    };
    const QColor removedColor = blendHighlight(colors.bgSurface, colors.danger);
    const QColor addedColor = blendHighlight(colors.bgSurface, colors.success);
    const QColor modifiedColor = blendHighlight(colors.bgSurface, colors.warning);

    QVector<QPair<int, QColor>> srcMarks;
    QVector<QPair<int, QColor>> dstMarks;
    for (const auto &line : diff) {
        switch (line.kind) {
        case quesail::DdlDiffKind::Unchanged:
            break;
        case quesail::DdlDiffKind::Removed:
            if (line.sourceLine >= 0)
                srcMarks.push_back({line.sourceLine, removedColor});
            break;
        case quesail::DdlDiffKind::Added:
            if (line.targetLine >= 0)
                dstMarks.push_back({line.targetLine, addedColor});
            break;
        case quesail::DdlDiffKind::Modified:
            if (line.sourceLine >= 0)
                srcMarks.push_back({line.sourceLine, modifiedColor});
            if (line.targetLine >= 0)
                dstMarks.push_back({line.targetLine, modifiedColor});
            break;
        }
    }
    sourceDdlEditor_->setDiffLineHighlights(std::move(srcMarks));
    targetDdlEditor_->setDiffLineHighlights(std::move(dstMarks));
}

void DataTransferPane::onTargetDdlEdited() {
    if (updatingDdlProgrammatically_)
        return;
    quesail::MigrationObjectPlan *parentTable = nullptr;
    if (auto *sub = findSubObjectPlanMutable(currentPlan_, activePreviewObjectKey_, &parentTable)) {
        const QString edited = targetDdlEditor_->textSnapshot();
        if (edited == sub->activeTargetDdl())
            return;
        sub->editedDdl = edited;
        sub->manuallyEdited = true;
        sub->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
        if (parentTable)
            syncTableSplitDdlFromSubObjects(*parentTable);

        applyDiffHighlightsToEditors(quesail::computeDdlLineDiff(sub->sourceDdl, edited));
        applyBadgeStyle(previewStatusBadge_, QStringLiteral("已手动编辑"), QStringLiteral("staging"));
        previewObjectModel_->refreshObjectByKey(sub->objectKey);
        objectModel_->refreshObjectByKey(sub->objectKey);
        if (parentTable) {
            previewObjectModel_->refreshObjectByKey(parentTable->objectKey);
            objectModel_->refreshObjectByKey(parentTable->objectKey);
        }
        updateActionStates();
        return;
    }
    if (findTablePlanForDataKeyConst(currentPlan_, activePreviewObjectKey_))
        return;
    auto *obj = findObjectPlanMutable(currentPlan_, activePreviewObjectKey_);
    if (!obj)
        return;
    const QString edited = targetDdlEditor_->textSnapshot();
    if (edited == obj->activeTargetDdl())
        return;
    obj->editedDdl = edited;
    obj->manuallyEdited = true;
    obj->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;

    const auto diff = quesail::computeDdlLineDiff(obj->sourceDdl, edited);
    applyDiffHighlightsToEditors(diff);
    applyBadgeStyle(previewStatusBadge_, QStringLiteral("已手动编辑"), QStringLiteral("staging"));
    previewObjectModel_->refreshObjectByKey(obj->objectKey);
    objectModel_->refreshObjectByKey(obj->objectKey);
    updateActionStates();
}

void DataTransferPane::saveManualDdlEdit() {
    if (isTaskArchived())
        return;
    quesail::MigrationObjectPlan *parentTable = nullptr;
    if (auto *sub = findSubObjectPlanMutable(currentPlan_, activePreviewObjectKey_, &parentTable)) {
        sub->editedDdl = targetDdlEditor_->textSnapshot();
        sub->manuallyEdited = true;
        sub->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
        if (parentTable)
            syncTableSplitDdlFromSubObjects(*parentTable);
        previewObjectModel_->refreshObjectByKey(sub->objectKey);
        objectModel_->refreshObjectByKey(sub->objectKey);
        applyBadgeStyle(previewStatusBadge_, QStringLiteral("已手动编辑"), QStringLiteral("staging"));
        updateActionStates();
        return;
    }
    if (findTablePlanForDataKeyConst(currentPlan_, activePreviewObjectKey_))
        return;
    auto *obj = findObjectPlanMutable(currentPlan_, activePreviewObjectKey_);
    if (!obj)
        return;
    obj->editedDdl = targetDdlEditor_->textSnapshot();
    obj->manuallyEdited = true;
    obj->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
    previewObjectModel_->refreshObjectByKey(obj->objectKey);
    objectModel_->refreshObjectByKey(obj->objectKey);
    applyBadgeStyle(previewStatusBadge_, QStringLiteral("已手动编辑"), QStringLiteral("staging"));
    updateActionStates();
}

void DataTransferPane::applyDegradedPlan() {
    if (isTaskArchived())
        return;
    quesail::MigrationObjectPlan *parentTable = nullptr;
    auto *sub = findSubObjectPlanMutable(currentPlan_, activePreviewObjectKey_, &parentTable);
    if (!sub || sub->degradedDdl.trimmed().isEmpty())
        return;
    sub->editedDdl = sub->degradedDdl;
    sub->manuallyEdited = true;
    sub->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
    if (parentTable)
        syncTableSplitDdlFromSubObjects(*parentTable);
    refreshSqlAndDiffPreview();
    previewObjectModel_->refreshObjectByKey(sub->objectKey);
    objectModel_->refreshObjectByKey(sub->objectKey);
    if (parentTable) {
        previewObjectModel_->refreshObjectByKey(parentTable->objectKey);
        objectModel_->refreshObjectByKey(parentTable->objectKey);
    }
    applyBadgeStyle(previewStatusBadge_, QStringLiteral("已采用降级方案"), QStringLiteral("staging"));
    updateActionStates();
}

void DataTransferPane::revertDdlEdit() {
    if (isTaskArchived())
        return;
    quesail::MigrationObjectPlan *parentTable = nullptr;
    if (auto *sub = findSubObjectPlanMutable(currentPlan_, activePreviewObjectKey_, &parentTable)) {
        sub->editedDdl.clear();
        sub->manuallyEdited = false;
        if (sub->disposition != quesail::ConversionDisposition::Equivalent || !sub->incompatibilityCategory.isEmpty()) {
            sub->conversionStatus = quesail::conversionStatusFromDisposition(sub->disposition);
        } else {
            sub->conversionStatus = sub->conversionNotes.isEmpty()
                                        ? quesail::DdlConversionStatus::AutoSuccess
                                        : quesail::DdlConversionStatus::Warning;
        }
        if (parentTable)
            syncTableSplitDdlFromSubObjects(*parentTable);
        refreshSqlAndDiffPreview();
        previewObjectModel_->refreshObjectByKey(sub->objectKey);
        objectModel_->refreshObjectByKey(sub->objectKey);
        updateActionStates();
        return;
    }
    if (findTablePlanForDataKeyConst(currentPlan_, activePreviewObjectKey_))
        return;
    auto *obj = findObjectPlanMutable(currentPlan_, activePreviewObjectKey_);
    if (!obj)
        return;
    obj->editedDdl.clear();
    obj->manuallyEdited = false;
    obj->aiPreConverted = false;
    obj->conversionStatus = obj->conversionNotes.isEmpty()
                                ? quesail::DdlConversionStatus::AutoSuccess
                                : quesail::DdlConversionStatus::Warning;
    refreshSqlAndDiffPreview();
    previewObjectModel_->refreshObjectByKey(obj->objectKey);
    objectModel_->refreshObjectByKey(obj->objectKey);
    updateActionStates();
}

void DataTransferPane::copyTargetDdl() {
    const QString text = targetDdlEditor_->textSnapshot().trimmed();
    if (!text.isEmpty())
        QApplication::clipboard()->setText(text);
}

void DataTransferPane::exportAllObjectsSql() {
    QString script;
    auto appendStmt = [&script](const QString &header, const QString &sql) {
        const QString trimmed = sql.trimmed();
        if (trimmed.isEmpty())
            return;
        script += header;
        script += QLatin1Char('\n');
        script += trimmed;
        if (!trimmed.endsWith(QLatin1Char(';')))
            script += QLatin1Char(';');
        script += QStringLiteral("\n\n");
    };

    // 1..7 阶段按依赖顺序导出
    const int stages[] = {1, 2, 4, 5, 6, 7};
    for (const int s : stages) {
        if (s == 4) {
            QVector<QPair<int, QString>> stage4Entries;
            for (const auto &obj : currentPlan_.objects) {
                if (!obj.selected || obj.kind != quesail::MigrationObjectKind::Table)
                    continue;
                for (const auto &sub : obj.subObjects) {
                    if (!sub.selected)
                        continue;
                    int subRank = 3;
                    if (sub.kind == quesail::MigrationObjectKind::Index)
                        subRank = sub.unique ? 0 : 1;
                    else if (sub.kind == quesail::MigrationObjectKind::Constraint)
                        subRank = 2;
                    stage4Entries.push_back(
                        {subRank, quesail::trText(QStringLiteral("-- [阶段 4] %1.%2 · %3 (%4)\n%5"))
                                      .arg(obj.schema, obj.name, sub.name,
                                           quesail::migrationObjectKindLabel(sub.kind),
                                           sub.activeTargetDdl().trimmed())});
                }
            }
            std::stable_sort(stage4Entries.begin(), stage4Entries.end(),
                             [](const auto &a, const auto &b) { return a.first < b.first; });
            for (const auto &entry : stage4Entries) {
                const int nl = entry.second.indexOf(QLatin1Char('\n'));
                appendStmt(entry.second.left(nl), entry.second.mid(nl + 1));
            }
            continue;
        }
        for (const auto &obj : currentPlan_.objects) {
            if (!obj.selected || quesail::migrationStageOrder(obj.kind) != s)
                continue;
            QString ddl = obj.activeTargetDdl().trimmed();
            if (s == 2 && !obj.manuallyEdited && !obj.splitDdl.baseTableSql.trimmed().isEmpty()) {
                ddl = obj.splitDdl.baseTableSql.trimmed();
                if (!obj.splitDdl.primaryKeySql.trimmed().isEmpty())
                    ddl += QStringLiteral(";\n") + obj.splitDdl.primaryKeySql.trimmed();
            }
            appendStmt(quesail::trText(QStringLiteral("-- [阶段 %1] %2.%3 (%4)"))
                           .arg(s)
                           .arg(obj.schema, obj.name, quesail::migrationObjectKindLabel(obj.kind)),
                       ddl);
        }
    }
    if (script.trimmed().isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("导出 SQL 脚本"),
                                                QStringLiteral("当前没有可导出的已选对象 DDL。"));
        return;
    }
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出全部迁移 SQL 脚本"), ctx,
        QStringLiteral("迁移目标DDL"), QStringLiteral("SQL 脚本 (*.sql)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    const QByteArray bytes = script.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出 SQL 失败"), file.errorString());
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出 SQL 成功"),
                                            quesail::trText(QStringLiteral("SQL 脚本已保存至：\n%1")).arg(path));
}

void DataTransferPane::clearAiSuggestions() {
    if (activeAiCompletion_) {
        activeAiCompletion_->cancel();
        activeAiCompletion_->deleteLater();
        activeAiCompletion_.clear();
    }
    aiSuggestionsByKey_.clear();
    currentAiSuggestionKey_.clear();
    currentAiSuggestion_ = quesail::AiConversionSuggestion{};
    if (aiChangesModel_)
        aiChangesModel_->setChanges(&currentAiSuggestion_.changes);
    if (aiConfidenceBadge_)
        applyBadgeStyle(aiConfidenceBadge_, QStringLiteral("置信度：-"), QStringLiteral("neutral"));
    if (aiRisksLabel_)
        aiRisksLabel_->setText(defaultAiRisksPrompt());
}

void DataTransferPane::syncAiPanelForActiveObject() {
    if (!currentAiSuggestionKey_.isEmpty() && currentAiSuggestionKey_ != activePreviewObjectKey_ &&
        aiSuggestionsByKey_.contains(currentAiSuggestionKey_)) {
        aiSuggestionsByKey_[currentAiSuggestionKey_] = currentAiSuggestion_;
    }

    const auto *activeSub = !activePreviewObjectKey_.isEmpty()
                                ? findSubObjectPlanConst(currentPlan_, activePreviewObjectKey_, nullptr)
                                : nullptr;
    if (activeSub && !activeSub->allowAiSuggestion) {
        currentAiSuggestionKey_.clear();
        currentAiSuggestion_ = quesail::AiConversionSuggestion{};
        if (aiChangesModel_)
            aiChangesModel_->setChanges(&currentAiSuggestion_.changes);
        if (aiConfidenceBadge_)
            applyBadgeStyle(aiConfidenceBadge_, QStringLiteral("置信度：-"), QStringLiteral("neutral"));
        if (aiRisksLabel_) {
            aiRisksLabel_->setText(
                QStringLiteral("该对象属于物理存储能力不兼容（可跳过），不影响表结构、主键及数据完整性，无需 AI 强行生成替代 SQL。"));
        }
        return;
    }

    if (!activePreviewObjectKey_.isEmpty() && currentAiSuggestionKey_ == activePreviewObjectKey_) {
        if (aiSuggestionsByKey_.contains(activePreviewObjectKey_))
            aiSuggestionsByKey_[activePreviewObjectKey_] = currentAiSuggestion_;
        return;
    }

    auto applyRenderedSuggestion = [this](const quesail::AiConversionSuggestion &suggestion) {
        const QString conf = suggestion.confidence.isEmpty() ? QStringLiteral("中") : suggestion.confidence;
        const QString confKind = (conf == QStringLiteral("高"))
                                     ? QStringLiteral("success")
                                     : (conf == QStringLiteral("低") ? QStringLiteral("danger") : QStringLiteral("warning"));
        applyBadgeStyle(aiConfidenceBadge_, quesail::trText(QStringLiteral("置信度：%1")).arg(conf), confKind);
        if (suggestion.risks.isEmpty()) {
            aiRisksLabel_->setText(quesail::trText(QStringLiteral("AI 建议已生成（共 %1 条语义改造点），请勾选后点击「应用勾选变更」"))
                                       .arg(suggestion.changes.size()));
        } else {
            aiRisksLabel_->setText(quesail::trText(QStringLiteral("风险提示：%1")).arg(suggestion.risks.join(QStringLiteral("；"))));
        }
    };

    if (!activePreviewObjectKey_.isEmpty() && aiSuggestionsByKey_.contains(activePreviewObjectKey_)) {
        currentAiSuggestionKey_ = activePreviewObjectKey_;
        currentAiSuggestion_ = aiSuggestionsByKey_.value(activePreviewObjectKey_);
        if (aiChangesModel_)
            aiChangesModel_->setChanges(&currentAiSuggestion_.changes);
        applyRenderedSuggestion(currentAiSuggestion_);
    } else {
        currentAiSuggestionKey_.clear();
        currentAiSuggestion_ = quesail::AiConversionSuggestion{};
        if (aiChangesModel_)
            aiChangesModel_->setChanges(&currentAiSuggestion_.changes);
        if (aiConfidenceBadge_)
            applyBadgeStyle(aiConfidenceBadge_, QStringLiteral("置信度：-"), QStringLiteral("neutral"));
        if (aiRisksLabel_)
            aiRisksLabel_->setText(defaultAiRisksPrompt());
    }
}

void DataTransferPane::requestAiSuggestion(bool iterativeAutoRetry,
                                           const QString &compileError,
                                           const QString &previousAttemptDdl,
                                           int remainingAutoRounds) {
    if (!isAiAssistEnabled() || isTaskArchived())
        return;
    const QString targetObjectKey = activePreviewObjectKey_;
    quesail::AiConversionContext ctx;
    if (auto *obj = findObjectPlanMutable(currentPlan_, targetObjectKey)) {
        ctx.schema = obj->schema;
        ctx.objectName = obj->name;
        ctx.kind = obj->kind;
        ctx.sourceDdl = obj->sourceDdl;
        ctx.callsObjects = obj->dependsOn;
        ctx.calledByObjects = obj->referencedBy;
        ctx.knownRuleNotes = obj->conversionNotes;
    } else if (auto *sub = findSubObjectPlanMutable(currentPlan_, targetObjectKey, nullptr)) {
        if (!sub->allowAiSuggestion) {
            syncAiPanelForActiveObject();
            updateActionStates();
            return;
        }
        ctx.schema = sub->schema;
        ctx.objectName = sub->name;
        ctx.kind = sub->kind;
        ctx.sourceDdl = sub->sourceDdl;
        ctx.knownRuleNotes = sub->conversionNotes;
    } else {
        return;
    }

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    ctx.sourceKind = srcOpt ? srcOpt->driver : quesail::DatabaseKind::Unknown;
    ctx.sourceVersion = srcOpt ? srcOpt->serverVersion : QString{};
    ctx.targetKind = dstOpt ? dstOpt->driver : quesail::DatabaseKind::Unknown;
    ctx.targetVersion = dstOpt ? dstOpt->serverVersion : QString{};
    ctx.previousCompileError = compileError;
    ctx.previousAttemptDdl = previousAttemptDdl;

    if (!aiPanel_->isVisible()) {
        aiPanel_->show();
        toggleAiPanelButton_->setText(QStringLiteral("折叠 AI 面板"));
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    if (remoteReq) {
        if (activeAiCompletion_) {
            activeAiCompletion_->cancel();
            activeAiCompletion_->deleteLater();
        }
        activeAiCompletion_ = new quesail::AiCompletion(this);
        setTaskBusy(true);
        aiRisksLabel_->setText(iterativeAutoRetry
                                   ? quesail::trText(QStringLiteral("正在调用远程 AI 结合共享记忆修复编译错误（剩余自动修复轮次：%1）"))
                                         .arg(remainingAutoRounds)
                                   : QStringLiteral("正在调用远程 AI 模型结合任务共享记忆生成方言转换建议"));

        quesail::MigrationErrorRecord errContextRec;
        const quesail::MigrationErrorRecord *errPtr = nullptr;
        for (const auto &e : lastReport_.errors) {
            if (e.objectKey == targetObjectKey && !e.resolvedManually) {
                errPtr = &e;
                break;
            }
        }
        if (!errPtr && !compileError.trimmed().isEmpty()) {
            errContextRec.objectKey = targetObjectKey;
            errContextRec.stepId = QStringLiteral("S4");
            errContextRec.kind = ctx.kind;
            errContextRec.phase = quesail::MigrationPhase::SchemaCreate;
            errContextRec.category = quesail::classifyMigrationError(compileError);
            errContextRec.errorCode = quesail::extractMigrationErrorCode(compileError);
            errContextRec.rawMessage = compileError;
            errContextRec.failedSql = previousAttemptDdl;
            errPtr = &errContextRec;
        }
        quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
        QStringList referencedMemIds;
        const QJsonArray messages = quesail::buildMigrationAgentFixMessages(
            currentMemory_, currentPlan_, targetObjectKey,
            ctx.sourceKind, ctx.sourceVersion, ctx.targetKind, ctx.targetVersion,
            errPtr, &referencedMemIds);

        QPointer<DataTransferPane> guarded(this);
        auto *comp = activeAiCompletion_.data();

        connect(comp, &quesail::AiCompletion::completed, this,
                [this, guarded, comp, ctx, targetObjectKey, iterativeAutoRetry, remainingAutoRounds, referencedMemIds](const QString &answer) {
            if (!guarded)
                return;
            if (activeAiCompletion_ == comp)
                activeAiCompletion_.clear();
            comp->deleteLater();
            setTaskBusy(false);

            quesail::AiConversionSuggestion parsed;
            std::optional<quesail::MigrationVerifiedRule> suggestedRule;
            if (!quesail::parseMigrationAgentFixResponse(answer, parsed, &suggestedRule)) {
                parsed = quesail::runRuleBasedRoutineConversion(ctx);
                parsed.risks.prepend(QStringLiteral("远程模型输出未能解析为结构化 JSON，已回退至本地规则转换"));
            }
            if (!referencedMemIds.isEmpty()) {
                parsed.risks.prepend(quesail::trText(QStringLiteral("已参考 %1 条任务共享记忆 (%2)"))
                                         .arg(referencedMemIds.size())
                                         .arg(referencedMemIds.mid(0, 3).join(QStringLiteral(", "))));
            }
            if (suggestedRule && copilotPanel_) {
                copilotPanel_->appendActivityLine(
                    quesail::trText(QStringLiteral("AI 为 %1 提炼候选改写规律：%2 -> %3"))
                        .arg(ctx.objectName, suggestedRule->sourcePattern.left(48), suggestedRule->targetPattern.left(48)));
            }
            finishAiSuggestion(targetObjectKey, parsed, iterativeAutoRetry, remainingAutoRounds);
        });

        connect(comp, &quesail::AiCompletion::failed, this,
                [this, guarded, comp, ctx, targetObjectKey, iterativeAutoRetry, remainingAutoRounds](const QString &errMsg) {
            if (!guarded)
                return;
            if (activeAiCompletion_ == comp)
                activeAiCompletion_.clear();
            comp->deleteLater();
            setTaskBusy(false);

            quesail::AiConversionSuggestion fallback = quesail::runRuleBasedRoutineConversion(ctx);
            fallback.risks.prepend(quesail::trText(QStringLiteral("远程 AI 调用失败（%1），已回退至本地规则转换")).arg(errMsg));
            finishAiSuggestion(targetObjectKey, fallback, iterativeAutoRetry, remainingAutoRounds);
        });

        comp->send(*remoteReq, messages);
        return;
    }

    // Offline deterministic rule-based conversion off the GUI thread
    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    aiRisksLabel_->setText(iterativeAutoRetry
                               ? quesail::trText(QStringLiteral("正在通过离线规则引擎自动修复编译错误（剩余轮次：%1）"))
                                     .arg(remainingAutoRounds)
                               : QStringLiteral("未配置远程 AI 模型，正在运行离线规则转换引擎"));

    auto out = std::make_shared<quesail::AiConversionSuggestion>();
    QPointer<DataTransferPane> guarded(this);
    auto *thread = QThread::create([ctx, out] {
        quesail::ui::safeRunWorker("data-transfer-rule", [&] {
            *out = quesail::runRuleBasedRoutineConversion(ctx);
        }, [](const QString &) {});
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, targetObjectKey, iterativeAutoRetry, remainingAutoRounds] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();
        finishAiSuggestion(targetObjectKey, *out, iterativeAutoRetry, remainingAutoRounds);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::finishAiSuggestion(const QString &objectKey,
                                          const quesail::AiConversionSuggestion &suggestion,
                                          bool iterativeAutoRetry,
                                          int remainingAutoRounds) {
    if (!objectKey.isEmpty())
        aiSuggestionsByKey_.insert(objectKey, suggestion);

    if (objectKey == activePreviewObjectKey_) {
        currentAiSuggestionKey_ = objectKey;
        currentAiSuggestion_ = suggestion;
        aiChangesModel_->setChanges(&currentAiSuggestion_.changes);

        const QString conf = suggestion.confidence.isEmpty() ? QStringLiteral("中") : suggestion.confidence;
        const QString confKind = (conf == QStringLiteral("高"))
                                     ? QStringLiteral("success")
                                     : (conf == QStringLiteral("低") ? QStringLiteral("danger") : QStringLiteral("warning"));
        applyBadgeStyle(aiConfidenceBadge_, quesail::trText(QStringLiteral("置信度：%1")).arg(conf), confKind);

        if (suggestion.risks.isEmpty()) {
            aiRisksLabel_->setText(quesail::trText(QStringLiteral("AI 建议已生成（共 %1 条语义改造点），请勾选后点击「应用勾选变更」"))
                                       .arg(suggestion.changes.size()));
        } else {
            aiRisksLabel_->setText(quesail::trText(QStringLiteral("风险提示：%1")).arg(suggestion.risks.join(QStringLiteral("；"))));
        }
    }

    if (iterativeAutoRetry && !suggestion.convertedCode.trimmed().isEmpty()) {
        quesail::MigrationObjectPlan *parentTable = nullptr;
        if (auto *obj = findObjectPlanMutable(currentPlan_, objectKey)) {
            obj->editedDdl = suggestion.convertedCode;
            obj->manuallyEdited = true;
            obj->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
            if (objectKey == activePreviewObjectKey_)
                refreshSqlAndDiffPreview();
            previewObjectModel_->refreshObjectByKey(obj->objectKey);
            objectModel_->refreshObjectByKey(obj->objectKey);
        } else if (auto *sub = findSubObjectPlanMutable(currentPlan_, objectKey, &parentTable)) {
            sub->editedDdl = suggestion.convertedCode;
            sub->manuallyEdited = true;
            sub->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
            if (parentTable)
                syncTableSplitDdlFromSubObjects(*parentTable);
            if (objectKey == activePreviewObjectKey_)
                refreshSqlAndDiffPreview();
            previewObjectModel_->refreshObjectByKey(sub->objectKey);
            objectModel_->refreshObjectByKey(sub->objectKey);
        }
        if (objectKey == activePreviewObjectKey_) {
            setProperty("pendingAutoCompileRounds", remainingAutoRounds);
            testExecuteTargetObjectDdl();
        }
    }
    updateActionStates();
}

void DataTransferPane::applyAcceptedAiChanges() {
    if (currentAiSuggestionKey_ != activePreviewObjectKey_)
        return;
    quesail::MigrationObjectPlan *parentTable = nullptr;
    auto *obj = findObjectPlanMutable(currentPlan_, activePreviewObjectKey_);
    auto *sub = obj ? nullptr : findSubObjectPlanMutable(currentPlan_, activePreviewObjectKey_, &parentTable);
    if (!obj && !sub)
        return;

    QString updatedDdl = currentAiSuggestion_.convertedCode.trimmed();
    const bool allAccepted = std::all_of(
        currentAiSuggestion_.changes.cbegin(), currentAiSuggestion_.changes.cend(),
        [](const quesail::AiConversionChange &ch) { return ch.accepted; });

    if (!allAccepted && !currentAiSuggestion_.changes.isEmpty()) {
        updatedDdl = obj ? obj->activeTargetDdl() : sub->activeTargetDdl();
        for (const auto &ch : currentAiSuggestion_.changes) {
            if (ch.accepted && !ch.sourceSnippet.isEmpty()) {
                const QString replacement = (ch.targetSnippet == QStringLiteral("<移除>")) ? QString{} : ch.targetSnippet;
                updatedDdl.replace(ch.sourceSnippet, replacement, Qt::CaseInsensitive);
            }
        }
    }

    if (updatedDdl.trimmed().isEmpty())
        return;

    if (!currentAiSuggestionKey_.isEmpty())
        aiSuggestionsByKey_[currentAiSuggestionKey_] = currentAiSuggestion_;

    if (obj) {
        obj->editedDdl = updatedDdl;
        obj->manuallyEdited = true;
        obj->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
        refreshSqlAndDiffPreview();
        previewObjectModel_->refreshObjectByKey(obj->objectKey);
        objectModel_->refreshObjectByKey(obj->objectKey);
    } else if (sub) {
        sub->editedDdl = updatedDdl;
        sub->manuallyEdited = true;
        sub->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
        if (parentTable)
            syncTableSplitDdlFromSubObjects(*parentTable);
        refreshSqlAndDiffPreview();
        previewObjectModel_->refreshObjectByKey(sub->objectKey);
        objectModel_->refreshObjectByKey(sub->objectKey);
    }
    updateActionStates();
}

void DataTransferPane::copyAiSuggestionSql() {
    const QString text = currentAiSuggestion_.convertedCode.trimmed();
    if (!text.isEmpty())
        QApplication::clipboard()->setText(text);
}

void DataTransferPane::exportAiSuggestionSql() {
    const QString text = currentAiSuggestion_.convertedCode.trimmed();
    if (text.isEmpty())
        return;
    const auto dstOpt = findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出 AI 转换 SQL"), ctx,
        QStringLiteral("AI转换SQL"), QStringLiteral("SQL 脚本 (*.sql)"));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    const QByteArray bytes = text.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), file.errorString());
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出成功"),
                                            quesail::trText(QStringLiteral("AI 转换 SQL 已保存至：\n%1")).arg(path));
}

void DataTransferPane::testExecuteTargetObjectDdl() {
    if (busy_ || externalBusy_ || isTaskArchived()) {
        setProperty("pendingAutoCompileRounds", QVariant{});
        return;
    }

    const QVariant pendingVar = property("pendingAutoCompileRounds");
    setProperty("pendingAutoCompileRounds", QVariant{});
    const int remainingAutoRounds = pendingVar.isValid()
                                        ? pendingVar.toInt()
                                        : (isAiAssistEnabled() && aiAutoRetryCheck_->isChecked() ? aiMaxRoundsInput_->value() : 0);

    const QString targetObjectKey = activePreviewObjectKey_;
    const auto *obj = findObjectPlanConst(currentPlan_, targetObjectKey);
    const auto *sub = obj ? nullptr : findSubObjectPlanConst(currentPlan_, targetObjectKey, nullptr);
    if (!obj && !sub)
        return;
    const QString ddl = targetDdlEditor_->textSnapshot().trimmed();
    if (ddl.isEmpty())
        return;

    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    const QString targetSchema = selectedTargetSchema();
    const auto execKind = obj ? obj->kind : sub->kind;
    const QString rawTargetName = obj ? obj->targetName : sub->targetName;
    const QString fallbackName = obj ? obj->name : sub->name;
    const QString targetName = rawTargetName.trimmed().isEmpty() ? fallbackName : rawTargetName.trimmed();
    const auto conflict = static_cast<quesail::ObjectConflictPolicy>(objectConflictSelect_->currentData().toInt());

    const auto disp = obj ? obj->disposition : sub->disposition;
    const bool allowAi = obj ? obj->allowAiSuggestion : sub->allowAiSuggestion;
    const auto guard = quesail::validateMigrationAiCandidate(
        ddl, dstProfile->driver, execKind, targetName, disp, allowAi, &currentMemory_, targetObjectKey);
    if (!guard.allowed) {
        const QString guardReason = guard.blockedReasons.join(QStringLiteral("；"));
        quesail::MigrationAttemptEntry blocked;
        blocked.stepId = QStringLiteral("S4");
        blocked.phase = quesail::MigrationPhase::SchemaCreate;
        blocked.errorCategory = quesail::MigrationErrorCategory::Syntax;
        blocked.errorCode = QStringLiteral("GUARD_BLOCKED");
        blocked.errorMessage = guardReason;
        blocked.triedSqlPreview = ddl;
        blocked.outcome = QStringLiteral("rejected_by_guard");
        blocked.rejectedHypothesis = guardReason;
        quesail::recordMigrationAttempt(currentMemory_, targetObjectKey, std::move(blocked));
        saveCurrentTaskMemory();
        syncCopilotSummary();
        if (copilotPanel_)
            copilotPanel_->appendActivityLine(quesail::trText(QStringLiteral("安全护栏拦截 %1：%2")).arg(targetName, guardReason));

        if (targetObjectKey == activePreviewObjectKey_ && isAiAssistEnabled() && aiAutoRetryCheck_->isChecked() &&
            remainingAutoRounds > 0 && !guard.duplicateAttempt) {
            aiRisksLabel_->setText(quesail::trText(QStringLiteral("本地预检拦截：%1 · 正在自动修正")).arg(guardReason));
            requestAiSuggestion(true, guardReason, ddl, remainingAutoRounds - 1);
            return;
        }
        applyBadgeStyle(previewStatusBadge_, QStringLiteral("预检拦截"), QStringLiteral("warning"));
        quesail::ui::MessageDialog::warning(this, QStringLiteral("安全护栏 / 语法预检未通过"), guardReason);
        updateActionStates();
        return;
    }

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    auto out = std::make_shared<quesail::SingleObjectExecutionResult>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([dst = *dstProfile, targetSchema, ddl, execKind,
                                    targetName, conflict, cancel, out] {
        try {
            *out = quesail::executeSingleObjectDdl(dst, targetSchema, ddl, execKind, targetName, conflict, cancel);
        } catch (const std::exception &e) {
            out->ok = false;
            out->errorMessage = QString::fromUtf8(e.what());
        } catch (...) {
            out->ok = false;
            out->errorMessage = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, ddl, targetObjectKey, targetName, remainingAutoRounds] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        if (out->ok) {
            quesail::MigrationAttemptEntry succ;
            succ.stepId = QStringLiteral("S4");
            succ.phase = quesail::MigrationPhase::SchemaCreate;
            succ.triedSqlPreview = ddl;
            succ.outcome = QStringLiteral("succeeded");
            quesail::recordMigrationAttempt(currentMemory_, targetObjectKey, std::move(succ));
            saveCurrentTaskMemory();
            syncCopilotSummary();
            if (copilotPanel_) {
                copilotPanel_->appendActivityLine(
                    quesail::trText(QStringLiteral("目标库测试通过 %1（已写入任务共享记忆）")).arg(targetName));
            }
            if (targetObjectKey == activePreviewObjectKey_) {
                applyBadgeStyle(previewStatusBadge_, QStringLiteral("目标库测试通过"), QStringLiteral("success"));
                aiRisksLabel_->setText(QStringLiteral("目标库编译执行测试通过"));
            }
            updateActionStates();
            return;
        }

        quesail::MigrationAttemptEntry failAtt;
        failAtt.stepId = QStringLiteral("S4");
        failAtt.phase = quesail::MigrationPhase::SchemaCreate;
        failAtt.errorCategory = quesail::classifyMigrationError(out->errorMessage);
        failAtt.errorCode = out->errorCode;
        failAtt.errorMessage = out->errorMessage;
        failAtt.triedSqlPreview = ddl;
        failAtt.outcome = QStringLiteral("failed");
        failAtt.rejectedHypothesis = quesail::trText(QStringLiteral("目标库报错：%1")).arg(out->errorMessage.left(120));
        quesail::recordMigrationAttempt(currentMemory_, targetObjectKey, std::move(failAtt));
        saveCurrentTaskMemory();
        syncCopilotSummary();

        if (targetObjectKey == activePreviewObjectKey_ && isAiAssistEnabled() && aiAutoRetryCheck_->isChecked() && remainingAutoRounds > 0) {
            aiRisksLabel_->setText(
                quesail::trText(QStringLiteral("目标库编译报错：%1 · 正在触发 AI 自动修复（剩余 %2 轮）"))
                    .arg(truncateBounded(out->errorMessage, 180))
                    .arg(remainingAutoRounds));
            requestAiSuggestion(true, out->errorMessage, ddl, remainingAutoRounds - 1);
            return;
        }

        if (targetObjectKey == activePreviewObjectKey_) {
            applyBadgeStyle(previewStatusBadge_, QStringLiteral("目标库测试失败"), QStringLiteral("danger"));
            aiRisksLabel_->setText(quesail::trText(QStringLiteral("编译失败：%1")).arg(out->errorMessage));
        }
        quesail::ui::MessageDialog::warning(this, QStringLiteral("目标库测试失败"), out->errorMessage);
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

// ============================================================================
// Page 4 Actions: Execution, Pause/Resume, Stop, Throttling, Logs, Single-Table, Webhook
// ============================================================================

void DataTransferPane::applyPendingFilters() {
    const int catVal = pendingCategoryFilter_->currentData().toInt();
    const QString kindKey = pendingKindFilter_->currentData().toString();
    const QString search = pendingSearchInput_->text();
    pendingErrorModel_->setFilters(catVal, kindKey, search);
    updateActionStates();
}

void DataTransferPane::onPendingErrorSelected() {
    const auto idx = pendingErrorTableView_->currentIndex();
    const auto *err = idx.isValid() ? pendingErrorModel_->errorAtVisibleRow(idx.row()) : nullptr;
    if (!err) {
        pendingRawErrorView_->clear();
        if (pendingFailedSqlView_)
            pendingFailedSqlView_->setPlainText({});
        if (pendingSourceDdlView_)
            pendingSourceDdlView_->setPlainText({});
        pendingFixDdlEditor_->setPlainText({});
        updateActionStates();
        return;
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

    const quesail::MigrationObjectPlan *subParent = nullptr;
    const auto *obj = findObjectPlanConst(currentPlan_, err->objectKey);
    const auto *sub = obj ? nullptr : findSubObjectPlanConst(currentPlan_, err->objectKey, &subParent);
    const auto *dataTable = (!obj && !sub) ? findTablePlanForDataKeyConst(currentPlan_, err->objectKey) : nullptr;
    const auto *repObj = findReportResultByKey(lastReport_, err->objectKey);

    const quesail::MigrationObjectPlan *parentObj = subParent ? subParent : dataTable;
    if (!parentObj && repObj && !repObj->parentObjectKey.isEmpty())
        parentObj = findObjectPlanConst(currentPlan_, repObj->parentObjectKey);

    const quesail::FailedObjectExportContext expCtx = buildFailedExportContext();
    const QString srcVerDesc = expCtx.sourceVersion.isEmpty()
                                   ? quesail::databaseKindName(expCtx.sourceDriver)
                                   : QStringLiteral("%1 %2").arg(quesail::databaseKindName(expCtx.sourceDriver), expCtx.sourceVersion);
    const QString dstVerDesc = expCtx.targetVersion.isEmpty()
                                   ? quesail::databaseKindName(expCtx.targetDriver)
                                   : QStringLiteral("%1 %2").arg(quesail::databaseKindName(expCtx.targetDriver), expCtx.targetVersion);

    QString convReason;
    if (sub) {
        convReason = quesail::ddlConversionStatusLabel(sub->conversionStatus);
        if (!sub->conversionNotes.isEmpty())
            convReason += QStringLiteral("（%1）").arg(sub->conversionNotes.join(QStringLiteral("；")));
    } else if (obj) {
        convReason = quesail::ddlConversionStatusLabel(obj->conversionStatus);
        if (!obj->conversionNotes.isEmpty())
            convReason += QStringLiteral("（%1）").arg(obj->conversionNotes.join(QStringLiteral("；")));
    }

    QStringList errHeaderLines;
    errHeaderLines << quesail::trText(QStringLiteral("源库：%1 → 目标库：%2 | 对象类型：%3"))
                          .arg(srcVerDesc, dstVerDesc, quesail::migrationObjectKindLabel(err->kind));
    if (!convReason.isEmpty())
        errHeaderLines << quesail::trText(QStringLiteral("DDL 转换状态：%1")).arg(convReason);
    errHeaderLines << QStringLiteral("[%1 · %2%3] %4")
                          .arg(quesail::migrationPhaseLabel(err->phase),
                               quesail::migrationErrorCategoryLabel(err->category),
                               err->errorCode.isEmpty() ? QString{} : QStringLiteral(" · ") + err->errorCode,
                               err->rawMessage);
    if (!err->suggestedAction.trimmed().isEmpty())
        errHeaderLines << quesail::trText(QStringLiteral("建议：%1")).arg(err->suggestedAction);
    pendingRawErrorView_->setPlainText(errHeaderLines.join(QLatin1Char('\n')));

    QString sourceDdl;
    if (sub)
        sourceDdl = sub->sourceDdl;
    else if (obj)
        sourceDdl = obj->sourceDdl;
    else if (repObj)
        sourceDdl = repObj->sourceDdl;

    if (sourceDdl.trimmed().isEmpty() && parentObj) {
        const QString pFull = parentObj->schema.isEmpty()
                                  ? parentObj->name
                                  : QStringLiteral("%1.%2").arg(parentObj->schema, parentObj->name);
        sourceDdl = quesail::trText(QStringLiteral("-- 源对象无独立 DDL 语句，以下为所属父对象 (%1 %2) 的源库 DDL：\n%3"))
                        .arg(quesail::migrationObjectKindLabel(parentObj->kind),
                             pFull,
                             parentObj->sourceDdl.trimmed().isEmpty()
                                 ? QStringLiteral("-- (父对象未采集到源库 DDL)")
                                 : parentObj->sourceDdl.trimmed());
    }

    QString fixDdl = err->failedSql;
    if (sub && !sub->activeTargetDdl().trimmed().isEmpty())
        fixDdl = sub->activeTargetDdl();
    else if (obj && !displayTargetDdlForObject(*obj).trimmed().isEmpty())
        fixDdl = displayTargetDdlForObject(*obj);
    else if (dataTable && !dataTable->previewInsertSql.trimmed().isEmpty())
        fixDdl = dataTable->previewInsertSql;
    else if (repObj && !repObj->targetDdl.trimmed().isEmpty())
        fixDdl = repObj->targetDdl;

    if (pendingFailedSqlView_)
        pendingFailedSqlView_->setPlainText(err->failedSql);
    if (pendingSourceDdlView_)
        pendingSourceDdlView_->setPlainText(sourceDdl);
    pendingFixDdlEditor_->setPlainText(fixDdl);
    updateActionStates();
}

void DataTransferPane::savePendingDdlRewrite() {
    if (isTaskArchived())
        return;
    const auto idx = pendingErrorTableView_->currentIndex();
    auto *err = idx.isValid() ? pendingErrorModel_->errorAtVisibleRow(idx.row()) : nullptr;
    if (!err)
        return;

    const QString edited = pendingFixDdlEditor_->textSnapshot().trimmed();
    if (edited.isEmpty())
        return;

    quesail::MigrationObjectPlan *subParent = nullptr;
    if (auto *obj = findObjectPlanMutable(currentPlan_, err->objectKey)) {
        obj->editedDdl = edited;
        obj->manuallyEdited = true;
        obj->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
        if (obj->objectKey == activePreviewObjectKey_)
            refreshSqlAndDiffPreview();
        previewObjectModel_->refreshObjectByKey(obj->objectKey);
        objectModel_->refreshObjectByKey(obj->objectKey);
    } else if (auto *sub = findSubObjectPlanMutable(currentPlan_, err->objectKey, &subParent)) {
        sub->editedDdl = edited;
        sub->manuallyEdited = true;
        sub->conversionStatus = quesail::DdlConversionStatus::ManuallyEdited;
        if (subParent)
            syncTableSplitDdlFromSubObjects(*subParent);
        if (sub->objectKey == activePreviewObjectKey_)
            refreshSqlAndDiffPreview();
        previewObjectModel_->refreshObjectByKey(sub->objectKey);
        objectModel_->refreshObjectByKey(sub->objectKey);
    }
    for (auto &rep : lastReport_.objects) {
        if (rep.objectKey == err->objectKey) {
            rep.targetDdl = edited;
            break;
        }
    }
    err->failedSql = edited;
    if (pendingFailedSqlView_)
        pendingFailedSqlView_->setPlainText(edited);
    updateActionStates();
}

void DataTransferPane::triggerAiFixForPendingError() {
    const auto idx = pendingErrorTableView_->currentIndex();
    const auto *err = idx.isValid() ? pendingErrorModel_->errorAtVisibleRow(idx.row()) : nullptr;
    if (!isAiAssistEnabled() || !err || busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto *obj = findObjectPlanConst(currentPlan_, err->objectKey);
    const auto *sub = obj ? nullptr : findSubObjectPlanConst(currentPlan_, err->objectKey, nullptr);
    const auto *repObj = findReportResultByKey(lastReport_, err->objectKey);
    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));

    quesail::AiConversionContext ctx;
    ctx.schema = err->schema;
    ctx.objectName = err->objectName;
    ctx.kind = err->kind;
    ctx.sourceKind = srcOpt ? srcOpt->driver : quesail::DatabaseKind::Unknown;
    ctx.sourceVersion = srcOpt ? srcOpt->serverVersion : QString{};
    ctx.targetKind = dstOpt ? dstOpt->driver : quesail::DatabaseKind::Unknown;
    ctx.targetVersion = dstOpt ? dstOpt->serverVersion : QString{};
    if (obj && !obj->sourceDdl.isEmpty())
        ctx.sourceDdl = obj->sourceDdl;
    else if (sub && !sub->sourceDdl.isEmpty())
        ctx.sourceDdl = sub->sourceDdl;
    else if (repObj && !repObj->sourceDdl.isEmpty())
        ctx.sourceDdl = repObj->sourceDdl;
    else
        ctx.sourceDdl = err->failedSql;
    ctx.previousAttemptDdl = pendingFixDdlEditor_->textSnapshot();
    ctx.previousCompileError = err->rawMessage;
    if (obj) {
        ctx.callsObjects = obj->dependsOn;
        ctx.calledByObjects = obj->referencedBy;
        ctx.knownRuleNotes = obj->conversionNotes;
    } else if (sub) {
        ctx.knownRuleNotes = sub->conversionNotes;
    }

    if (const auto l2Rule = quesail::findMatchingVerifiedRule(
            currentMemory_,
            quesail::normalizeMigrationErrorSignature(err->errorCode, err->rawMessage, err->phase, err->category),
            err->category,
            err->stepId.isEmpty() ? QStringLiteral("S4") : err->stepId,
            ctx.previousAttemptDdl)) {
        bool changed = false;
        const QString patched = quesail::applyVerifiedRewriteRule(*l2Rule, ctx.previousAttemptDdl, &changed);
        if (changed && !patched.trimmed().isEmpty()) {
            pendingFixDdlEditor_->setPlainText(patched);
            if (copilotPanel_) {
                copilotPanel_->appendActivityLine(
                    quesail::trText(QStringLiteral("为 %1 直接套用 L2 已验证规则[%2]（0 次远程调用）"))
                        .arg(err->objectName, l2Rule->ruleId));
            }
            updateActionStates();
            return;
        }
    }

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
    if (remoteReq) {
        if (activeAiCompletion_) {
            activeAiCompletion_->cancel();
            activeAiCompletion_->deleteLater();
        }
        activeAiCompletion_ = new quesail::AiCompletion(this);
        setTaskBusy(true);
        quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
        const QJsonArray messages = quesail::buildMigrationAgentFixMessages(
            currentMemory_, currentPlan_, err->objectKey,
            ctx.sourceKind, ctx.sourceVersion, ctx.targetKind, ctx.targetVersion, err);
        QPointer<DataTransferPane> guarded(this);
        auto *comp = activeAiCompletion_.data();

        connect(comp, &quesail::AiCompletion::completed, this, [this, guarded, comp, ctx](const QString &answer) {
            if (!guarded)
                return;
            if (activeAiCompletion_ == comp)
                activeAiCompletion_.clear();
            comp->deleteLater();
            setTaskBusy(false);

            quesail::AiConversionSuggestion parsed;
            if (!quesail::parseMigrationAgentFixResponse(answer, parsed))
                parsed = quesail::runRuleBasedRoutineConversion(ctx);
            if (!parsed.convertedCode.trimmed().isEmpty())
                pendingFixDdlEditor_->setPlainText(parsed.convertedCode);
            updateActionStates();
        });
        connect(comp, &quesail::AiCompletion::failed, this, [this, guarded, comp, ctx](const QString &) {
            if (!guarded)
                return;
            if (activeAiCompletion_ == comp)
                activeAiCompletion_.clear();
            comp->deleteLater();
            setTaskBusy(false);

            const auto fallback = quesail::runRuleBasedRoutineConversion(ctx);
            if (!fallback.convertedCode.trimmed().isEmpty())
                pendingFixDdlEditor_->setPlainText(fallback.convertedCode);
            updateActionStates();
        });
        comp->send(*remoteReq, messages);
        return;
    }

    setTaskBusy(true);
    auto out = std::make_shared<quesail::AiConversionSuggestion>();
    QPointer<DataTransferPane> guarded(this);
    auto *thread = QThread::create([ctx, out] {
        quesail::ui::safeRunWorker("data-transfer-rule", [&] {
            *out = quesail::runRuleBasedRoutineConversion(ctx);
        }, [](const QString &) {});
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeThread_.clear();
        if (!out->convertedCode.trimmed().isEmpty())
            pendingFixDdlEditor_->setPlainText(out->convertedCode);
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::retrySinglePendingError() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;
    const auto idx = pendingErrorTableView_->currentIndex();
    const auto *err = idx.isValid() ? pendingErrorModel_->errorAtVisibleRow(idx.row()) : nullptr;
    if (!err)
        return;

    savePendingDdlRewrite();

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    const QSet<QString> targetKeys{err->objectKey};
    const quesail::MigrationExecutionOptions opts = buildExecutionOptionsFromUi();

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    auto planPtr = std::make_shared<quesail::MigrationTaskPlan>(buildTaskSnapshotFromUi());
    auto ckptPtr = std::make_shared<quesail::MigrationCheckpoint>(currentCheckpoint_);
    auto prevErrors = lastReport_.errors;
    auto retryReport = std::make_shared<quesail::MigrationTaskReport>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([src = *srcProfile, dst = *dstProfile, planPtr, opts,
                                    targetKeys, prevErrors, ckptPtr, retryReport, cancel] {
        quesail::ui::safeRunWorker(
            "data-transfer-retry",
            [&] {
                *retryReport = quesail::retryFailedMigrationObjects(
                    src, dst, *planPtr, opts, targetKeys, prevErrors, ckptPtr.get(), cancel);
            },
            [retryReport](const QString &err) {
                quesail::MigrationErrorRecord rec;
                rec.category = quesail::MigrationErrorCategory::Other;
                rec.rawMessage = err;
                retryReport->errors.push_back(std::move(rec));
            });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, planPtr, ckptPtr, retryReport, targetKeys] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();
        currentPlan_ = std::move(*planPtr);
        currentCheckpoint_ = std::move(*ckptPtr);

        // Merge retried results into lastReport_
        QHash<QString, quesail::MigrationObjectResult> newResByKey;
        for (const auto &r : retryReport->objects)
            newResByKey.insert(r.objectKey, r);
        for (auto &orig : lastReport_.objects) {
            if (newResByKey.contains(orig.objectKey))
                orig = newResByKey.value(orig.objectKey);
        }
        QVector<quesail::MigrationErrorRecord> mergedErrors;
        for (const auto &e : lastReport_.errors) {
            if (!targetKeys.contains(e.objectKey))
                mergedErrors.push_back(e);
        }
        for (const auto &e : retryReport->errors)
            mergedErrors.push_back(e);
        lastReport_.errors = std::move(mergedErrors);
        lastReport_.errorCategoryCounts.clear();
        bool hasUnresolved = false;
        for (const auto &e : lastReport_.errors) {
            if (!e.resolvedManually) {
                hasUnresolved = true;
                lastReport_.errorCategoryCounts[e.category] = lastReport_.errorCategoryCounts.value(e.category, 0) + 1;
            }
        }
        currentTask_.status = hasUnresolved
                                  ? quesail::MigrationTaskStatus::CompletedWithErrors
                                  : quesail::MigrationTaskStatus::Completed;

        populateResultViews(lastReport_, false);
        refreshCheckpointSelector();
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::batchRetryPendingErrors() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    QSet<QString> targetKeys = pendingErrorModel_->checkedObjectKeys();
    if (targetKeys.isEmpty()) {
        for (const auto &e : lastReport_.errors) {
            if (!e.resolvedManually)
                targetKeys.insert(e.objectKey);
        }
    }
    if (targetKeys.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("批量重试"),
                                                QStringLiteral("当前没有待重试的失败对象。"));
        return;
    }

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    const quesail::MigrationExecutionOptions opts = buildExecutionOptionsFromUi();

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    auto planPtr = std::make_shared<quesail::MigrationTaskPlan>(buildTaskSnapshotFromUi());
    auto ckptPtr = std::make_shared<quesail::MigrationCheckpoint>(currentCheckpoint_);
    auto prevErrors = lastReport_.errors;
    auto retryReport = std::make_shared<quesail::MigrationTaskReport>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([src = *srcProfile, dst = *dstProfile, planPtr, opts,
                                    targetKeys, prevErrors, ckptPtr, retryReport, cancel] {
        quesail::ui::safeRunWorker(
            "data-transfer-retry",
            [&] {
                *retryReport = quesail::retryFailedMigrationObjects(
                    src, dst, *planPtr, opts, targetKeys, prevErrors, ckptPtr.get(), cancel);
            },
            [retryReport](const QString &err) {
                quesail::MigrationErrorRecord rec;
                rec.category = quesail::MigrationErrorCategory::Other;
                rec.rawMessage = err;
                retryReport->errors.push_back(std::move(rec));
            });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, planPtr, ckptPtr, retryReport, targetKeys] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();
        currentPlan_ = std::move(*planPtr);
        currentCheckpoint_ = std::move(*ckptPtr);

        QHash<QString, quesail::MigrationObjectResult> newResByKey;
        for (const auto &r : retryReport->objects)
            newResByKey.insert(r.objectKey, r);
        for (auto &orig : lastReport_.objects) {
            if (newResByKey.contains(orig.objectKey))
                orig = newResByKey.value(orig.objectKey);
        }
        QVector<quesail::MigrationErrorRecord> mergedErrors;
        for (const auto &e : lastReport_.errors) {
            if (!targetKeys.contains(e.objectKey))
                mergedErrors.push_back(e);
        }
        for (const auto &e : retryReport->errors)
            mergedErrors.push_back(e);
        lastReport_.errors = std::move(mergedErrors);
        lastReport_.errorCategoryCounts.clear();
        bool hasUnresolved = false;
        for (const auto &e : lastReport_.errors) {
            if (!e.resolvedManually) {
                hasUnresolved = true;
                lastReport_.errorCategoryCounts[e.category] = lastReport_.errorCategoryCounts.value(e.category, 0) + 1;
            }
        }
        currentTask_.status = hasUnresolved
                                  ? quesail::MigrationTaskStatus::CompletedWithErrors
                                  : quesail::MigrationTaskStatus::Completed;

        populateResultViews(lastReport_, false);
        refreshCheckpointSelector();
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

quesail::FailedObjectExportContext DataTransferPane::buildFailedExportContext() const {
    quesail::FailedObjectExportContext ctx;
    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));

    ctx.sourceDriver = lastReport_.sourceDriver != quesail::DatabaseKind::Unknown
                           ? lastReport_.sourceDriver
                           : (currentTask_.sourceDriver != quesail::DatabaseKind::Unknown
                                  ? currentTask_.sourceDriver
                                  : (srcOpt ? srcOpt->driver : quesail::DatabaseKind::Unknown));
    ctx.sourceVersion = !lastReport_.sourceVersion.trimmed().isEmpty()
                            ? lastReport_.sourceVersion.trimmed()
                            : (!currentPortrait_.version.trimmed().isEmpty()
                                   ? currentPortrait_.version.trimmed()
                                   : (srcOpt ? srcOpt->serverVersion.trimmed() : QString{}));

    ctx.targetDriver = lastReport_.targetDriver != quesail::DatabaseKind::Unknown
                           ? lastReport_.targetDriver
                           : (currentTask_.targetDriver != quesail::DatabaseKind::Unknown
                                  ? currentTask_.targetDriver
                                  : (dstOpt ? dstOpt->driver : quesail::DatabaseKind::Unknown));
    ctx.targetVersion = !lastReport_.targetVersion.trimmed().isEmpty()
                            ? lastReport_.targetVersion.trimmed()
                            : (!currentTargetPortrait_.version.trimmed().isEmpty()
                                   ? currentTargetPortrait_.version.trimmed()
                                   : (dstOpt ? dstOpt->serverVersion.trimmed() : QString{}));
    ctx.objectResults = lastReport_.objects;
    return ctx;
}

void DataTransferPane::writeFailedDiagnosticSqlFile(const QSet<QString> &keys,
                                                    const QString &dialogTitle,
                                                    const QString &defaultBaseName) {
    const QString sql = quesail::exportFailedObjectsSql(
        currentPlan_, lastReport_.errors, keys, buildFailedExportContext());
    if (sql.trimmed().isEmpty()) {
        quesail::ui::MessageDialog::information(this, dialogTitle,
                                                QStringLiteral("当前没有可导出的失败对象信息。"));
        return;
    }
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    const quesail::ui::ExportContext ctx = dstOpt
                                               ? quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema())
                                               : quesail::ui::ExportContext{};
    const QString path = quesail::ui::chooseExportFile(
        this, dialogTitle, ctx, defaultBaseName, QStringLiteral("SQL 脚本 (*.sql)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    const QByteArray bytes = sql.toUtf8();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), file.errorString());
        return;
    }
    quesail::ui::MessageDialog::information(this, QStringLiteral("导出成功"),
                                            quesail::trText(QStringLiteral("失败对象诊断与 SQL 已导出至：\n%1")).arg(path));
}

void DataTransferPane::exportFailedPendingSql() {
    writeFailedDiagnosticSqlFile({}, QStringLiteral("导出全部失败对象 SQL"), QStringLiteral("全部失败对象诊断与DDL"));
}

void DataTransferPane::exportSingleFailedPendingSql() {
    if (!pendingErrorTableView_ || !pendingErrorModel_)
        return;
    const auto idx = pendingErrorTableView_->currentIndex();
    const auto *err = idx.isValid() ? pendingErrorModel_->errorAtVisibleRow(idx.row()) : nullptr;
    if (!err) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("导出当前失败对象 SQL"),
                                                QStringLiteral("请先选择一条失败对象记录。"));
        return;
    }
    QString cleanName = err->objectName.isEmpty() ? QStringLiteral("object") : err->objectName;
    cleanName.replace(QLatin1Char('/'), QLatin1Char('_'))
        .replace(QLatin1Char(':'), QLatin1Char('_'));
    writeFailedDiagnosticSqlFile({err->objectKey},
                                 QStringLiteral("导出当前失败对象 SQL"),
                                 quesail::trText(QStringLiteral("失败对象_%1")).arg(cleanName));
}

void DataTransferPane::exportSingleReportObjectError() {
    if (!reportTableView_ || !reportModel_)
        return;
    const auto idx = reportTableView_->currentIndex();
    const auto *obj = idx.isValid() ? reportModel_->objectAtVisibleRow(idx.row()) : nullptr;
    if (!obj) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("导出当前失败对象 SQL"),
                                                QStringLiteral("请先在对象处理明细中选择一行。"));
        return;
    }
    QString cleanName = obj->objectName.isEmpty() ? QStringLiteral("object") : obj->objectName;
    cleanName.replace(QLatin1Char('/'), QLatin1Char('_'))
        .replace(QLatin1Char(':'), QLatin1Char('_'));
    writeFailedDiagnosticSqlFile({obj->objectKey},
                                 QStringLiteral("导出当前失败对象 SQL"),
                                 quesail::trText(QStringLiteral("失败对象_%1")).arg(cleanName));
}

void DataTransferPane::markSelectedPendingResolved() {
    if (isTaskArchived())
        return;
    QSet<QString> keys = pendingErrorModel_->checkedObjectKeys();
    if (keys.isEmpty()) {
        const auto idx = pendingErrorTableView_->currentIndex();
        if (const auto *err = idx.isValid() ? pendingErrorModel_->errorAtVisibleRow(idx.row()) : nullptr)
            keys.insert(err->objectKey);
    }
    if (keys.isEmpty())
        return;

    for (auto &err : lastReport_.errors) {
        if (keys.contains(err.objectKey))
            err.resolvedManually = true;
    }
    for (auto &obj : lastReport_.objects) {
        if (keys.contains(obj.objectKey) && obj.status == QLatin1String("failed"))
            obj.status = QStringLiteral("resolved");
    }
    lastReport_.errorCategoryCounts.clear();
    bool hasUnresolved = false;
    for (const auto &e : lastReport_.errors) {
        if (!e.resolvedManually) {
            hasUnresolved = true;
            lastReport_.errorCategoryCounts[e.category] = lastReport_.errorCategoryCounts.value(e.category, 0) + 1;
        }
    }
    currentTask_.status = hasUnresolved
                              ? quesail::MigrationTaskStatus::CompletedWithErrors
                              : quesail::MigrationTaskStatus::Completed;
    populateResultViews(lastReport_, false);
    syncCurrentTaskSnapshot();
    persistCurrentTask();
    refreshTaskSelector();
    updateTaskStatusBadge();
}


void DataTransferPane::jumpToPendingFixForObject(const QString &schema, const QString &name) {
    resultSubTabs_->setCurrentIndex(1);
    if (name.isEmpty())
        return;
    {
        QSignalBlocker b1(pendingCategoryFilter_);
        QSignalBlocker b2(pendingKindFilter_);
        QSignalBlocker b3(pendingSearchInput_);
        pendingCategoryFilter_->setCurrentIndex(0);
        pendingKindFilter_->setCurrentIndex(0);
        pendingSearchInput_->clear();
    }
    applyPendingFilters();
    const int row = pendingErrorModel_->visibleRowForObject(schema, name);
    if (row >= 0) {
        pendingErrorTableView_->selectRow(row);
        onPendingErrorSelected();
    } else {
        pendingSearchInput_->setText(name);
        applyPendingFilters();
    }
}

void DataTransferPane::jumpToSelectedReportObjectError(bool onlyIfFailed) {
    if (!reportTableView_ || !reportModel_)
        return;
    const auto idx = reportTableView_->currentIndex();
    const auto *obj = idx.isValid() ? reportModel_->objectAtVisibleRow(idx.row()) : nullptr;
    if (!obj)
        return;
    if (obj->status == QLatin1String("failed")) {
        jumpToPendingFixForObject(obj->schema, obj->objectName);
        return;
    }
    if (onlyIfFailed && obj->status != QLatin1String("warning"))
        return;

    QString targetKey = obj->objectKey;
    if (targetKey.isEmpty()) {
        for (const auto &planObj : currentPlan_.objects) {
            if (planObj.kind == obj->kind &&
                planObj.schema.compare(obj->schema, Qt::CaseInsensitive) == 0 &&
                planObj.name.compare(obj->objectName, Qt::CaseInsensitive) == 0) {
                targetKey = planObj.objectKey;
                break;
            }
            if (obj->kind == quesail::MigrationObjectKind::TableData &&
                planObj.kind == quesail::MigrationObjectKind::Table &&
                planObj.schema.compare(obj->schema, Qt::CaseInsensitive) == 0 &&
                planObj.name.compare(obj->objectName, Qt::CaseInsensitive) == 0) {
                targetKey = makeTableDataObjectKey(planObj.schema, planObj.name);
                break;
            }
            for (const auto &sub : planObj.subObjects) {
                if (sub.kind == obj->kind &&
                    sub.schema.compare(obj->schema, Qt::CaseInsensitive) == 0 &&
                    (QStringLiteral("%1.%2").arg(planObj.name, sub.name).compare(obj->objectName, Qt::CaseInsensitive) == 0 ||
                     sub.name.compare(obj->objectName, Qt::CaseInsensitive) == 0)) {
                    targetKey = sub.objectKey;
                    break;
                }
            }
            if (!targetKey.isEmpty())
                break;
        }
    }
    setCurrentPageIndex(PageSqlPreviewAi);
    if (!targetKey.isEmpty()) {
        if (previewObjectModel_ && previewObjectModel_->visibleRowForKey(targetKey) < 0 && previewFilterSelect_) {
            previewFilterSelect_->setCurrentIndex(0);
        }
        selectPreviewObjectByKey(targetKey);
    }
}

void DataTransferPane::onReportObjectSelected() {
    if (reportObjectDetailView_) {
        const auto idx = reportTableView_ ? reportTableView_->currentIndex() : QModelIndex{};
        const auto *obj = (idx.isValid() && reportModel_) ? reportModel_->objectAtVisibleRow(idx.row()) : nullptr;
        if (!obj) {
            reportObjectDetailView_->clear();
        } else {
            const auto *planObj = findObjectPlanConst(currentPlan_, obj->objectKey);
            const auto *sub = planObj ? nullptr : findSubObjectPlanConst(currentPlan_, obj->objectKey, nullptr);
            const auto *dataTable = (!planObj && !sub) ? findTablePlanForDataKeyConst(currentPlan_, obj->objectKey) : nullptr;
            const int stageNum = obj->stageOrder > 0 ? obj->stageOrder : quesail::migrationStageOrder(obj->kind);
            const QString stageLabel = quesail::migrationStageLabel(static_cast<quesail::MigrationStage>(stageNum));
            const QString srcName = obj->schema.isEmpty() ? obj->objectName : QStringLiteral("%1.%2").arg(obj->schema, obj->objectName);
            const QString tgtName = obj->targetName.isEmpty() ? obj->objectName : obj->targetName;
            QStringList detailLines;
            if (obj->status == QLatin1String("skipped") && !obj->incompatibilityCategory.trimmed().isEmpty()) {
                detailLines << quesail::trText(QStringLiteral("🟡 已跳过 · %1")).arg(obj->incompatibilityCategory.trimmed())
                            << quesail::trText(QStringLiteral("对象：%1")).arg(obj->objectName)
                            << quesail::trText(QStringLiteral("类型：%1")).arg(obj->storageTypeLabel.trimmed().isEmpty()
                                                                 ? quesail::migrationObjectKindLabel(obj->kind)
                                                                 : obj->storageTypeLabel.trimmed())
                            << quesail::trText(QStringLiteral("原因：%1")).arg(!obj->incompatibilityReason.trimmed().isEmpty()
                                                                 ? obj->incompatibilityReason.trimmed()
                                                                 : obj->errorSummary.trimmed());
                if (!obj->migrationImpact.trimmed().isEmpty())
                    detailLines << quesail::trText(QStringLiteral("影响：%1")).arg(obj->migrationImpact.trimmed());
                if (!obj->migrationRecommendation.trimmed().isEmpty())
                    detailLines << quesail::trText(QStringLiteral("建议：%1")).arg(obj->migrationRecommendation.trimmed());
            } else {
                detailLines << quesail::trText(QStringLiteral("[%1 · %2] %3 → %4 · 状态：%5"))
                                   .arg(stageLabel,
                                        quesail::migrationObjectKindLabel(obj->kind),
                                        srcName,
                                        tgtName,
                                        resultStatusLabel(obj->status));
                if (!obj->errorSummary.trimmed().isEmpty())
                    detailLines << quesail::trText(QStringLiteral("原因/说明：%1")).arg(obj->errorSummary.trimmed());
                const QStringList notes = sub ? sub->conversionNotes : (planObj ? planObj->conversionNotes : QStringList{});
                if (!notes.isEmpty()) {
                    const QString joinedNotes = notes.join(QStringLiteral("；"));
                    if (!obj->errorSummary.contains(joinedNotes))
                        detailLines << quesail::trText(QStringLiteral("转换说明：%1")).arg(joinedNotes);
                }
            }
            const auto audit = quesail::semanticAuditSummary(obj->semanticAudit);
            if (!audit.isEmpty())
                detailLines << audit;
            const QString srcDdl = !obj->sourceDdl.trimmed().isEmpty()
                                       ? obj->sourceDdl.trimmed()
                                       : (sub ? sub->sourceDdl.trimmed()
                                              : (planObj ? planObj->sourceDdl.trimmed()
                                                         : (dataTable ? dataTable->previewSelectSql.trimmed() : QString{})));
            const QString dstDdl = !obj->targetDdl.trimmed().isEmpty()
                                       ? obj->targetDdl.trimmed()
                                       : (sub ? sub->activeTargetDdl().trimmed()
                                              : (planObj ? planObj->activeTargetDdl().trimmed()
                                                         : (dataTable ? dataTable->previewInsertSql.trimmed() : QString{})));
            if (!srcDdl.isEmpty())
                detailLines << quesail::trText(QStringLiteral("--- 源库 DDL ---\n%1")).arg(truncateBounded(srcDdl, 2000));
            if (!dstDdl.isEmpty())
                detailLines << quesail::trText(QStringLiteral("--- 目标库 DDL ---\n%1")).arg(truncateBounded(dstDdl, 2000));
            reportObjectDetailView_->setPlainText(detailLines.join(QLatin1Char('\n')));
        }
    }
    updateActionStates();
}

QString DataTransferPane::buildDiagnosticCopyBundle(const QString &objectKey,
                                                   const quesail::MigrationObjectResult *res,
                                                   const quesail::MigrationErrorRecord *err) const {
    const auto *planObj = findObjectPlanConst(currentPlan_, objectKey);
    const quesail::MigrationObjectPlan *subParent = nullptr;
    const auto *sub = planObj ? nullptr : findSubObjectPlanConst(currentPlan_, objectKey, &subParent);
    const auto *dataTable = (!planObj && !sub) ? findTablePlanForDataKeyConst(currentPlan_, objectKey) : nullptr;
    const auto *repRes = res ? res : findReportResultByKey(lastReport_, objectKey);
    const quesail::MigrationErrorRecord *repErr = err;
    if (!repErr && !objectKey.isEmpty()) {
        for (const auto &candidate : lastReport_.errors) {
            if (candidate.objectKey == objectKey) {
                repErr = &candidate;
                break;
            }
        }
    }

    auto kind = quesail::MigrationObjectKind::Table;
    int stageNum = 2;
    QString schema;
    QString srcName;
    QString tgtName;
    QString statusText;
    QStringList reasons;
    QString srcDdl;
    QString dstDdl;

    if (sub) {
        kind = sub->kind;
        stageNum = 4;
        schema = sub->schema;
        srcName = subParent ? QStringLiteral("%1.%2").arg(subParent->name, sub->name) : sub->name;
        tgtName = sub->targetName.trimmed().isEmpty() ? sub->name : sub->targetName.trimmed();
        statusText = repRes ? resultStatusLabel(repRes->status) : quesail::ddlConversionStatusLabel(sub->conversionStatus);
        if (!sub->conversionNotes.isEmpty())
            reasons << sub->conversionNotes.join(QStringLiteral("；"));
        srcDdl = sub->sourceDdl;
        dstDdl = sub->activeTargetDdl();
    } else if (dataTable) {
        kind = quesail::MigrationObjectKind::TableData;
        stageNum = 3;
        schema = dataTable->schema;
        srcName = dataTable->name;
        tgtName = dataTable->targetName.trimmed().isEmpty() ? dataTable->name : dataTable->targetName.trimmed();
        statusText = repRes ? resultStatusLabel(repRes->status) : QStringLiteral("数据模板");
        srcDdl = dataTable->previewSelectSql;
        dstDdl = dataTable->previewInsertSql;
    } else if (planObj) {
        kind = planObj->kind;
        stageNum = quesail::migrationStageOrder(kind);
        schema = planObj->schema;
        srcName = planObj->name;
        tgtName = planObj->targetName.trimmed().isEmpty() ? planObj->name : planObj->targetName.trimmed();
        statusText = repRes ? resultStatusLabel(repRes->status) : quesail::ddlConversionStatusLabel(planObj->conversionStatus);
        if (!planObj->conversionNotes.isEmpty())
            reasons << planObj->conversionNotes.join(QStringLiteral("；"));
        srcDdl = planObj->sourceDdl;
        dstDdl = planObj->activeTargetDdl();
    }

    if (repRes) {
        kind = repRes->kind;
        stageNum = repRes->stageOrder > 0 ? repRes->stageOrder : quesail::migrationStageOrder(kind);
        if (schema.isEmpty())
            schema = repRes->schema;
        if (srcName.isEmpty())
            srcName = repRes->objectName;
        if (tgtName.isEmpty())
            tgtName = repRes->targetName.trimmed().isEmpty() ? repRes->objectName : repRes->targetName.trimmed();
        statusText = resultStatusLabel(repRes->status);
        const auto audit = quesail::semanticAuditSummary(repRes->semanticAudit);
        if (!audit.isEmpty())
            reasons << audit;
        if (!repRes->errorSummary.trimmed().isEmpty())
            reasons << repRes->errorSummary.trimmed();
        if (srcDdl.trimmed().isEmpty())
            srcDdl = repRes->sourceDdl;
        if (dstDdl.trimmed().isEmpty())
            dstDdl = repRes->targetDdl;
    }

    if (repErr) {
        kind = repErr->kind;
        if (stageNum <= 0)
            stageNum = quesail::migrationStageOrder(kind);
        if (schema.isEmpty())
            schema = repErr->schema;
        if (srcName.isEmpty())
            srcName = repErr->objectName;
        if (tgtName.isEmpty())
            tgtName = repErr->objectName;
        if (!repErr->rawMessage.trimmed().isEmpty()) {
            reasons << QStringLiteral("[%1 · %2%3] %4")
                           .arg(quesail::migrationPhaseLabel(repErr->phase),
                                quesail::migrationErrorCategoryLabel(repErr->category),
                                repErr->errorCode.isEmpty() ? QString{} : QStringLiteral(" · ") + repErr->errorCode,
                                repErr->rawMessage.trimmed());
        }
        if (!repErr->suggestedAction.trimmed().isEmpty())
            reasons << quesail::trText(QStringLiteral("建议：%1")).arg(repErr->suggestedAction.trimmed());
        if (dstDdl.trimmed().isEmpty())
            dstDdl = repErr->failedSql;
    }

    const quesail::MigrationObjectPlan *parentObj = subParent ? subParent : dataTable;
    if (!parentObj && repRes && !repRes->parentObjectKey.isEmpty())
        parentObj = findObjectPlanConst(currentPlan_, repRes->parentObjectKey);

    const quesail::FailedObjectExportContext expCtx = buildFailedExportContext();
    const QString srcVerDesc = expCtx.sourceVersion.isEmpty()
                                   ? quesail::databaseKindName(expCtx.sourceDriver)
                                   : QStringLiteral("%1 %2").arg(quesail::databaseKindName(expCtx.sourceDriver), expCtx.sourceVersion);
    const QString dstVerDesc = expCtx.targetVersion.isEmpty()
                                   ? quesail::databaseKindName(expCtx.targetDriver)
                                   : QStringLiteral("%1 %2").arg(quesail::databaseKindName(expCtx.targetDriver), expCtx.targetVersion);

    reasons.removeDuplicates();
    const QString stageLabel = quesail::migrationStageLabel(static_cast<quesail::MigrationStage>(qBound(1, stageNum, 7)));
    const QString fullSrcName = schema.isEmpty() ? srcName : QStringLiteral("%1.%2").arg(schema, srcName);
    const QString reasonText = reasons.isEmpty() ? QStringLiteral("无失败或告警记录") : reasons.join(QStringLiteral("\n"));

    QStringList out;
    out << QStringLiteral("=== Quesail 跨库迁移诊断信息 ===");
    out << quesail::trText(QStringLiteral("源库：%1 → 目标库：%2")).arg(srcVerDesc, dstVerDesc);
    out << quesail::trText(QStringLiteral("对象：%1 → %2")).arg(fullSrcName, tgtName);
    out << quesail::trText(QStringLiteral("阶段：%1 | 类型：%2 | 状态：%3"))
               .arg(stageLabel, quesail::migrationObjectKindLabel(kind), statusText);
    if (parentObj && (srcDdl.trimmed().isEmpty() || subParent || dataTable)) {
        const QString pFull = parentObj->schema.isEmpty()
                                  ? parentObj->name
                                  : QStringLiteral("%1.%2").arg(parentObj->schema, parentObj->name);
        out << quesail::trText(QStringLiteral("所属父对象：%1 %2")).arg(quesail::migrationObjectKindLabel(parentObj->kind), pFull);
    }
    out << quesail::trText(QStringLiteral("原因：\n%1")).arg(reasonText);
    out << QString();
    out << QStringLiteral("--- 源库 DDL ---");
    if (!srcDdl.trimmed().isEmpty()) {
        out << srcDdl.trimmed();
    } else if (parentObj) {
        out << quesail::trText(QStringLiteral("-- (源对象无独立 DDL 语句，以下为所属父对象 %1 DDL)")).arg(parentObj->name);
        out << (parentObj->sourceDdl.trimmed().isEmpty() ? QStringLiteral("-- (父对象未采集到源库 DDL)") : parentObj->sourceDdl.trimmed());
    } else {
        out << QStringLiteral("-- (无源库 DDL)");
    }
    out << QString();
    out << QStringLiteral("--- 目标库 DDL ---");
    out << (dstDdl.trimmed().isEmpty() ? QStringLiteral("-- (无目标库 DDL)") : dstDdl.trimmed());
    return out.join(QLatin1Char('\n'));
}

void DataTransferPane::copyPreviewDiagnosticBundle() {
    if (activePreviewObjectKey_.isEmpty())
        return;
    const QString bundle = buildDiagnosticCopyBundle(activePreviewObjectKey_, nullptr, nullptr);
    if (!bundle.trimmed().isEmpty())
        QApplication::clipboard()->setText(bundle);
}

void DataTransferPane::copyReportDiagnosticBundle() {
    if (!reportTableView_ || !reportModel_)
        return;
    const auto idx = reportTableView_->currentIndex();
    const auto *obj = idx.isValid() ? reportModel_->objectAtVisibleRow(idx.row()) : nullptr;
    if (!obj)
        return;
    const QString bundle = buildDiagnosticCopyBundle(obj->objectKey, obj, nullptr);
    if (!bundle.trimmed().isEmpty())
        QApplication::clipboard()->setText(bundle);
}

void DataTransferPane::copyPendingDiagnosticBundle() {
    if (!pendingErrorTableView_ || !pendingErrorModel_)
        return;
    const auto idx = pendingErrorTableView_->currentIndex();
    const auto *err = idx.isValid() ? pendingErrorModel_->errorAtVisibleRow(idx.row()) : nullptr;
    if (!err)
        return;
    const QString bundle = buildDiagnosticCopyBundle(err->objectKey, nullptr, err);
    if (!bundle.trimmed().isEmpty())
        QApplication::clipboard()->setText(bundle);
}

void DataTransferPane::resolveSelectedReportWarning() {
    if (isTaskArchived() || !reportTableView_ || !reportModel_)
        return;
    const auto idx = reportTableView_->currentIndex();
    const auto *selObj = idx.isValid() ? reportModel_->objectAtVisibleRow(idx.row()) : nullptr;
    if (!selObj || selObj->status != QLatin1String("warning"))
        return;

    bool changed = false;
    for (auto &obj : lastReport_.objects) {
        const bool sameKey = !selObj->objectKey.isEmpty() && obj.objectKey == selObj->objectKey;
        const bool sameName = selObj->objectKey.isEmpty() && obj.kind == selObj->kind &&
                              obj.schema.compare(selObj->schema, Qt::CaseInsensitive) == 0 &&
                              obj.objectName.compare(selObj->objectName, Qt::CaseInsensitive) == 0;
        if ((sameKey || sameName) && obj.status == QLatin1String("warning")) {
            obj.status = QStringLiteral("resolved");
            if (!obj.errorSummary.contains(QStringLiteral("已人工确认"))) {
                obj.errorSummary = obj.errorSummary.trimmed().isEmpty()
                                       ? QStringLiteral("已人工确认告警")
                                       : quesail::trText(QStringLiteral("%1（已人工确认）")).arg(obj.errorSummary.trimmed());
            }
            changed = true;
            break;
        }
    }
    if (!changed)
        return;

    populateResultViews(lastReport_, false);
    syncCurrentTaskSnapshot();
    persistCurrentTask();
    refreshTaskSelector();
    updateTaskStatusBadge();
}


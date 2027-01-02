#include "data_transfer_internal.hpp"

namespace quesail::desktop::data_transfer_detail {

QString defaultAiRisksPrompt() {
    return QStringLiteral("点击「获取 AI 建议」可对存储过程、函数、触发器或复杂视图生成方言改写与风险提示");
}

QString truncateBounded(const QString &text, int maxChars) {
    if (text.size() <= maxChars)
        return text;
    return text.left(maxChars) + QStringLiteral("…");
}

void startSizedWorkerThread(QThread *thread) {
    if (!thread)
        return;
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

QString objectIconKeyForKind(quesail::MigrationObjectKind kind) {
    using K = quesail::MigrationObjectKind;
    switch (kind) {
    case K::Table:
    case K::TableData:
        return QStringLiteral("table");
    case K::View:
        return QStringLiteral("view");
    case K::MaterializedView:
        return QStringLiteral("materializedView");
    case K::Function:
        return QStringLiteral("function");
    case K::Procedure:
        return QStringLiteral("procedure");
    case K::Trigger:
        return QStringLiteral("trigger");
    case K::Sequence:
        return QStringLiteral("sequence");
    case K::Package:
        return QStringLiteral("package");
    case K::Type:
        return QStringLiteral("type");
    case K::DbLink:
        return QStringLiteral("link");
    case K::Index:
        return QStringLiteral("index");
    case K::Constraint:
        return QStringLiteral("check");
    case K::ForeignKey:
        return QStringLiteral("foreignKey");
    }
    return QStringLiteral("document");
}

quesail::sql::compiler::Dialect highlightDialectForDriver(quesail::DatabaseKind kind) {
    if (const auto d = quesail::compilerDialectFor(kind))
        return *d;
    if (quesail::isMySqlFamily(kind))
        return quesail::sql::compiler::Dialect::MySQL;
    if (quesail::usesOracleSql(kind))
        return quesail::sql::compiler::Dialect::Oracle;
    if (kind == quesail::DatabaseKind::SQLServer)
        return quesail::sql::compiler::Dialect::SQLServer;
    if (kind == quesail::DatabaseKind::SQLite)
        return quesail::sql::compiler::Dialect::SQLite;
    return quesail::sql::compiler::Dialect::PostgreSQL;
}

void applyBadgeStyle(QLabel *label, const QString &text, const QString &kind) {
    if (!label)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    label->setText(text);
    label->setProperty("badgeKind", kind);
    label->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:2px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

QString preCheckSeverityLabel(const quesail::PreCheckItem &item) {
    switch (item.severity) {
    case quesail::PreCheckSeverity::Pass:
        return quesail::trText(QStringLiteral("通过"));
    case quesail::PreCheckSeverity::Warning:
        return quesail::trText(QStringLiteral("警告"));
    case quesail::PreCheckSeverity::Blocker:
        return quesail::trText(item.userOverridden ? QStringLiteral("已强制忽略") : QStringLiteral("阻塞"));
    }
    return {};
}

QString selectionModeLabel(quesail::ObjectSelectionMode mode) {
    switch (mode) {
    case quesail::ObjectSelectionMode::AllLive:
        return quesail::trText(QStringLiteral("全量实时迁移"));
    case quesail::ObjectSelectionMode::Snapshot:
        return quesail::trText(QStringLiteral("快照一致性迁移"));
    case quesail::ObjectSelectionMode::Custom:
        return quesail::trText(QStringLiteral("自定义对象与分片"));
    }
    return {};
}

QString objectConflictLabel(quesail::ObjectConflictPolicy policy) {
    switch (policy) {
    case quesail::ObjectConflictPolicy::Skip:
        return quesail::trText(QStringLiteral("跳过已存在"));
    case quesail::ObjectConflictPolicy::Overwrite:
        return quesail::trText(QStringLiteral("覆盖重建"));
    case quesail::ObjectConflictPolicy::Rename:
        return quesail::trText(QStringLiteral("重命名保留"));
    }
    return {};
}

QString dataConflictLabel(quesail::DataConflictPolicy policy) {
    switch (policy) {
    case quesail::DataConflictPolicy::TruncateAndInsert:
        return quesail::trText(QStringLiteral("清空后写入"));
    case quesail::DataConflictPolicy::Append:
        return quesail::trText(QStringLiteral("追加写入"));
    case quesail::DataConflictPolicy::UpsertByPrimaryKey:
        return quesail::trText(QStringLiteral("按主键合并 Upsert"));
    }
    return {};
}

QString defaultSchemaHintForProfile(const quesail::ConnectionProfile &profile) {
    if (profile.driver == quesail::DatabaseKind::SQLite)
        return QStringLiteral("main");
    if (quesail::isMySqlFamily(profile.driver))
        return profile.database;
    return {};
}

QString errorStatusDisplay(const quesail::MigrationErrorRecord &err) {
    if (err.resolvedManually)
        return QStringLiteral("已标记解决");
    return truncateBounded(err.rawMessage, 140);
}

QString resultStatusLabel(const QString &status) {
    if (status == QLatin1String("pending"))
        return quesail::trText(QStringLiteral("等待执行"));
    if (status == QLatin1String("running"))
        return quesail::trText(QStringLiteral("迁移中"));
    if (status == QLatin1String("paused"))
        return quesail::trText(QStringLiteral("已暂停"));
    if (status == QLatin1String("cancelled"))
        return quesail::trText(QStringLiteral("已取消"));
    if (status == QLatin1String("success"))
        return quesail::trText(QStringLiteral("成功"));
    if (status == QLatin1String("warning"))
        return quesail::trText(QStringLiteral("警告"));
    if (status == QLatin1String("failed"))
        return quesail::trText(QStringLiteral("失败"));
    if (status == QLatin1String("skipped"))
        return quesail::trText(QStringLiteral("跳过"));
    if (status == QLatin1String("resolved"))
        return quesail::trText(QStringLiteral("已解决"));
    return status;
}

std::optional<quesail::AiModelRequest> resolveRemoteAiRequest(const QString &dataDirectory) {
    if (dataDirectory.trimmed().isEmpty())
        return std::nullopt;
    try {
        const QString workspace = quesail::localStorePath(dataDirectory);
        const auto catalog = quesail::loadAiProfiles(workspace);
        const auto *profile = quesail::activeAiProfile(catalog);
        if (!profile || profile->provider != quesail::AiProviderKind::Api)
            return std::nullopt;
        if (profile->endpoint.trimmed().isEmpty())
            return std::nullopt;
        auto secrets = quesail::loadAiProfileSecrets(workspace, *profile);
        if (secrets.key.isEmpty())
            secrets.key = qgetenv("QUESAIL_AI_API_KEY");
        auto req = quesail::aiModelRequest(*profile, secrets);
        if (!req.endpoint.isValid() || (req.key.isEmpty() && profile->sendApiKey))
            return std::nullopt;
        return req;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

QString makeTableDataObjectKey(const QString &schema, const QString &tableName) {
    return quesail::migrationObjectKindKey(quesail::MigrationObjectKind::TableData) +
           QLatin1Char(':') + schema + QLatin1Char(':') + tableName;
}

quesail::MigrationObjectPlan *findObjectPlanMutable(quesail::MigrationTaskPlan &plan, const QString &objectKey) {
    for (auto &obj : plan.objects) {
        if (obj.objectKey == objectKey)
            return &obj;
    }
    return nullptr;
}

const quesail::MigrationObjectPlan *findObjectPlanConst(const quesail::MigrationTaskPlan &plan,
                                                        const QString &objectKey) {
    for (const auto &obj : plan.objects) {
        if (obj.objectKey == objectKey)
            return &obj;
    }
    return nullptr;
}

quesail::MigrationObjectPlan *findTablePlanForDataKey(quesail::MigrationTaskPlan &plan, const QString &objectKey) {
    for (auto &obj : plan.objects) {
        if (obj.kind == quesail::MigrationObjectKind::Table &&
            makeTableDataObjectKey(obj.schema, obj.name) == objectKey) {
            return &obj;
        }
    }
    return nullptr;
}

const quesail::MigrationObjectPlan *findTablePlanForDataKeyConst(const quesail::MigrationTaskPlan &plan,
                                                                  const QString &objectKey) {
    for (const auto &obj : plan.objects) {
        if (obj.kind == quesail::MigrationObjectKind::Table &&
            makeTableDataObjectKey(obj.schema, obj.name) == objectKey) {
            return &obj;
        }
    }
    return nullptr;
}

quesail::TableSubObjectPlan *findSubObjectPlanMutable(quesail::MigrationTaskPlan &plan,
                                                      const QString &subKey,
                                                      quesail::MigrationObjectPlan **parentOut) {
    for (auto &obj : plan.objects) {
        if (obj.kind != quesail::MigrationObjectKind::Table)
            continue;
        for (auto &sub : obj.subObjects) {
            if (sub.objectKey == subKey) {
                if (parentOut)
                    *parentOut = &obj;
                return &sub;
            }
        }
    }
    return nullptr;
}

const quesail::TableSubObjectPlan *findSubObjectPlanConst(const quesail::MigrationTaskPlan &plan,
                                                          const QString &subKey,
                                                          const quesail::MigrationObjectPlan **parentOut) {
    for (const auto &obj : plan.objects) {
        if (obj.kind != quesail::MigrationObjectKind::Table)
            continue;
        for (const auto &sub : obj.subObjects) {
            if (sub.objectKey == subKey) {
                if (parentOut)
                    *parentOut = &obj;
                return &sub;
            }
        }
    }
    return nullptr;
}

void syncTableSplitDdlFromSubObjects(quesail::MigrationObjectPlan &tableObj) {
    tableObj.splitDdl.uniqueIndexSqls.clear();
    tableObj.splitDdl.normalIndexSqls.clear();
    tableObj.splitDdl.constraintSqls.clear();
    tableObj.splitDdl.foreignKeySqls.clear();
    for (const auto &sub : tableObj.subObjects) {
        const QString sql = sub.activeTargetDdl().trimmed();
        if (sql.isEmpty())
            continue;
        if (sub.kind == quesail::MigrationObjectKind::ForeignKey)
            tableObj.splitDdl.foreignKeySqls.append(sql);
        else if (sub.kind == quesail::MigrationObjectKind::Constraint)
            tableObj.splitDdl.constraintSqls.append(sql);
        else if (sub.unique)
            tableObj.splitDdl.uniqueIndexSqls.append(sql);
        else
            tableObj.splitDdl.normalIndexSqls.append(sql);
    }
}

QString displayTargetDdlForObject(const quesail::MigrationObjectPlan &obj) {
    if (obj.kind == quesail::MigrationObjectKind::Table && !obj.manuallyEdited &&
        !obj.splitDdl.baseTableSql.trimmed().isEmpty()) {
        QString ddl = obj.splitDdl.baseTableSql.trimmed();
        const QString pk = obj.splitDdl.primaryKeySql.trimmed();
        if (!pk.isEmpty()) {
            if (!ddl.endsWith(QLatin1Char(';')))
                ddl += QLatin1Char(';');
            ddl += QLatin1Char('\n') + pk;
            if (!ddl.endsWith(QLatin1Char(';')))
                ddl += QLatin1Char(';');
        }
        return ddl;
    }
    return obj.activeTargetDdl();
}

const quesail::MigrationObjectResult *findReportResultByKey(const quesail::MigrationTaskReport &report,
                                                             const QString &objectKey) {
    if (objectKey.isEmpty())
        return nullptr;
    for (const auto &r : report.objects) {
        if (r.objectKey == objectKey)
            return &r;
    }
    return nullptr;
}

QString formatDurationMs(qint64 elapsedMs) {
    if (elapsedMs < 1000)
        return QStringLiteral("%1 ms").arg(elapsedMs);
    const double secs = static_cast<double>(elapsedMs) / 1000.0;
    if (secs < 60.0)
        return QStringLiteral("%1 s").arg(secs, 0, 'f', 1);
    const qint64 totalSecs = elapsedMs / 1000;
    const qint64 mins = totalSecs / 60;
    const qint64 rem = totalSecs % 60;
    return quesail::trText(QStringLiteral("%1 分 %2 秒")).arg(mins).arg(rem);
}

QString extractStepIdFromCurrentStep(const QString &currentStep) {
    const QString s = currentStep.trimmed().toUpper();
    for (int i = 1; i <= 8; ++i) {
        const QString code = QStringLiteral("S%1").arg(i);
        if (s.startsWith(code))
            return code;
    }
    return QStringLiteral("S5");
}

QString inferLogLevel(const QString &msg, int errorCount) {
    Q_UNUSED(errorCount);
    if (msg.contains(QStringLiteral("失败")) || msg.contains(QStringLiteral("错误")) ||
        msg.contains(QLatin1String("ERROR"), Qt::CaseInsensitive)) {
        return QStringLiteral("ERROR");
    }
    if (msg.contains(QStringLiteral("警告")) || msg.contains(QStringLiteral("暂停")) ||
        msg.contains(QLatin1String("WARN"), Qt::CaseInsensitive)) {
        return QStringLiteral("WARN");
    }
    return QStringLiteral("INFO");
}

QString formatTaskLogLine(const quesail::MigrationTaskLogEntry &entry) {
    const QString ts = entry.timestamp.trimmed().isEmpty()
                           ? QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"))
                           : entry.timestamp;
    const QString step = entry.stepId.trimmed().isEmpty() ? QStringLiteral("S5") : entry.stepId;
    const QString level = entry.level.trimmed().isEmpty() ? QStringLiteral("INFO") : entry.level;
    if (entry.objectName.trimmed().isEmpty())
        return QStringLiteral("[%1] [%2] [%3] %4").arg(ts, step, level, entry.message);
    return QStringLiteral("[%1] [%2] [%3] [%4] %5")
        .arg(ts, step, level, entry.objectName, entry.message);
}

QString taskStatusBadgeKind(quesail::MigrationTaskStatus status) {
    switch (status) {
    case quesail::MigrationTaskStatus::Pending:
        return QStringLiteral("neutral");
    case quesail::MigrationTaskStatus::Profiling:
    case quesail::MigrationTaskStatus::PreChecking:
    case quesail::MigrationTaskStatus::Running:
        return QStringLiteral("staging");
    case quesail::MigrationTaskStatus::Paused:
        return QStringLiteral("warning");
    case quesail::MigrationTaskStatus::Completed:
    case quesail::MigrationTaskStatus::Confirmed:
        return QStringLiteral("success");
    case quesail::MigrationTaskStatus::CompletedWithErrors:
        return QStringLiteral("danger");
    case quesail::MigrationTaskStatus::Archived:
        return QStringLiteral("neutral");
    }
    return QStringLiteral("neutral");
}

QString generateUniqueTaskId(const QVector<quesail::MigrationTaskRecord> &existing) {
    const QString base = QStringLiteral("mig_%1")
                             .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss")));
    QSet<QString> used;
    for (const auto &t : existing)
        used.insert(t.taskId);
    if (!used.contains(base))
        return base;
    for (int n = 2; n < 1000; ++n) {
        const QString cand = QStringLiteral("%1_%2").arg(base).arg(n);
        if (!used.contains(cand))
            return cand;
    }
    return base + QLatin1Char('_') + QString::number(QDateTime::currentMSecsSinceEpoch());
}

} // namespace quesail::desktop::data_transfer_detail

using namespace quesail::desktop::data_transfer_detail;

// PortraitDetailModel

DataTransferPane::PortraitDetailModel::PortraitDetailModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void DataTransferPane::PortraitDetailModel::setPortrait(const quesail::SourceDatabasePortrait &portrait, const QString &filterKey) {
        beginResetModel();
        rows_.clear();

        auto appendTableGroup = [&](const QVector<quesail::SourceTablePortrait> &tables, const QString &cat,
                                    const QString &severity, const QString &extraNote) {
            for (const auto &t : tables) {
                if (rows_.size() >= kMaxPortraitRows)
                    break;
                QString metric = quesail::trText(QStringLiteral("%1 行 · %2"))
                                     .arg(t.rowCount)
                                     .arg(quesail::formatMigrationBytes(t.sizeBytes));
                QStringList attrs;
                if (!t.hasPrimaryKey)
                    attrs << quesail::trText(QStringLiteral("无主键"));
                if (t.hasLob)
                    attrs << quesail::trText(QStringLiteral("大字段(%1)")).arg(t.lobColumns.join(QStringLiteral(", ")));
                if (t.isPartitioned)
                    attrs << quesail::trText(QStringLiteral("分区表"));
                if (t.hasTrigger)
                    attrs << quesail::trText(QStringLiteral("含触发器"));
                if (!extraNote.isEmpty() && attrs.isEmpty())
                    attrs << extraNote;
                rows_.push_back({cat, t.schema, t.name, quesail::trText(QStringLiteral("表")), QStringLiteral("table"),
                                 metric, attrs.join(QStringLiteral(" · ")), severity});
            }
        };

        auto appendRisks = [&] {
            for (const auto &r : portrait.compatibilityRisks) {
                if (rows_.size() >= kMaxPortraitRows)
                    break;
                const QString sev = r.recommendedHandling == QStringLiteral("需人工")
                                        ? QStringLiteral("danger")
                                        : (r.recommendedHandling == QStringLiteral("AI 辅助")
                                               ? QStringLiteral("accent")
                                               : QStringLiteral("warning"));
                QString detailText = quesail::trText(r.detail);
                if (quesail::currentUiLanguage() != quesail::UiLanguage::ZhCn) {
                    static const QVector<QString> kLeadingKindKeys = {
                        QStringLiteral("物化视图"), QStringLiteral("存储过程"), QStringLiteral("自定义类型"),
                        QStringLiteral("触发器"), QStringLiteral("程序包"), QStringLiteral("视图"),
                        QStringLiteral("函数"), QStringLiteral("序列"), QStringLiteral("表"),
                    };
                    for (const QString &prefixKey : kLeadingKindKeys) {
                        const QString prefixWithSpace = prefixKey + QLatin1Char(' ');
                        if (detailText.startsWith(prefixWithSpace)) {
                            detailText = quesail::trText(prefixKey) + QLatin1Char(' ') + detailText.mid(prefixWithSpace.size());
                            break;
                        }
                    }
                }
                rows_.push_back({quesail::trText(QStringLiteral("兼容性风险")),
                                 r.schema,
                                 r.objectName,
                                 quesail::migrationObjectKindLabel(r.kind),
                                 objectIconKeyForKind(r.kind),
                                 quesail::trText(r.riskCategory) + QStringLiteral(" · ") + quesail::trText(r.recommendedHandling),
                                 detailText,
                                 sev});
            }
        };

        auto appendCircularFks = [&] {
            for (const auto &cycle : portrait.circularFkTables) {
                if (rows_.size() >= kMaxPortraitRows)
                    break;
                rows_.push_back({quesail::trText(QStringLiteral("外键循环引用")),
                                 QString{},
                                 cycle.tables.join(QStringLiteral(" -> ")),
                                 quesail::trText(QStringLiteral("外键环")),
                                 QStringLiteral("foreignKey"),
                                 quesail::trText(QStringLiteral("%1 张表形成环路")).arg(cycle.tables.size()),
                                 cycle.detail.isEmpty()
                                     ? quesail::trText(QStringLiteral("建议启用拆分表结构并延后补全外键"))
                                     : quesail::trText(cycle.detail),
                                 QStringLiteral("danger")});
            }
        };

        if (filterKey == QLatin1String("large")) {
            appendTableGroup(portrait.topLargestTables, quesail::trText(QStringLiteral("大表")), QStringLiteral("normal"),
                             quesail::trText(QStringLiteral("建议分片并行传输")));
        } else if (filterKey == QLatin1String("lob")) {
            appendTableGroup(portrait.lobTables, quesail::trText(QStringLiteral("大字段表")), QStringLiteral("warning"),
                             quesail::trText(QStringLiteral("注意批大小与内存占用")));
        } else if (filterKey == QLatin1String("partition")) {
            appendTableGroup(portrait.partitionedTables, quesail::trText(QStringLiteral("分区表")), QStringLiteral("warning"),
                             quesail::trText(QStringLiteral("核对目标库分区语法")));
        } else if (filterKey == QLatin1String("nopk")) {
            appendTableGroup(portrait.noPrimaryKeyTables, quesail::trText(QStringLiteral("无主键表")), QStringLiteral("warning"),
                             quesail::trText(QStringLiteral("无法使用按主键断点续传与 Upsert")));
        } else if (filterKey == QLatin1String("trigger")) {
            appendTableGroup(portrait.triggeredTables, quesail::trText(QStringLiteral("关联触发器")), QStringLiteral("warning"),
                             quesail::trText(QStringLiteral("迁移数据期间建议后置创建触发器")));
        } else if (filterKey == QLatin1String("circular_fk")) {
            appendCircularFks();
        } else if (filterKey == QLatin1String("risk")) {
            appendRisks();
        } else {
            appendRisks();
            appendCircularFks();
            appendTableGroup(portrait.topLargestTables, quesail::trText(QStringLiteral("Top 大表")), QStringLiteral("normal"), {});
            appendTableGroup(portrait.noPrimaryKeyTables, quesail::trText(QStringLiteral("无主键表")), QStringLiteral("warning"), {});
            appendTableGroup(portrait.lobTables, quesail::trText(QStringLiteral("含 LOB 字段表")), QStringLiteral("warning"), {});
            appendTableGroup(portrait.partitionedTables, quesail::trText(QStringLiteral("分区表")), QStringLiteral("normal"), {});
            appendTableGroup(portrait.triggeredTables, quesail::trText(QStringLiteral("含触发器表")), QStringLiteral("normal"), {});
        }
        endResetModel();
    }

int DataTransferPane::PortraitDetailModel::rowCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : rows_.size();
    }

int DataTransferPane::PortraitDetailModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 6;
    }

QVariant DataTransferPane::PortraitDetailModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("类别"));
        case 1:
            return QStringLiteral("Schema");
        case 2:
            return quesail::trText(QStringLiteral("对象名"));
        case 3:
            return quesail::trText(QStringLiteral("类型"));
        case 4:
            return quesail::trText(QStringLiteral("指标 / 风险"));
        case 5:
            return quesail::trText(QStringLiteral("详情 / 建议"));
        default:
            return {};
        }
    }

QVariant DataTransferPane::PortraitDetailModel::data(const QModelIndex &index, int role) const {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const auto &row = rows_[index.row()];
        if (role == Qt::DecorationRole && index.column() == 2)
            return quesail::ui::objectIcon(row.iconKey);
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return row.category;
            case 1:
                return row.schema;
            case 2:
                return row.objectName;
            case 3:
                return row.kindLabel;
            case 4:
                return truncateBounded(row.metric, kMaxDisplayChars);
            case 5:
                return truncateBounded(row.detail, kMaxDisplayChars);
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole && (index.column() == 0 || index.column() == 4)) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (row.severity == QLatin1String("danger"))
                return QColor(p.danger);
            if (row.severity == QLatin1String("warning"))
                return QColor(p.warning);
            if (row.severity == QLatin1String("accent"))
                return QColor(p.accent);
        }
        if (role == Qt::ToolTipRole) {
            return truncateBounded(QStringLiteral("[%1] %2.%3 · %4\n%5")
                                       .arg(row.category, row.schema, row.objectName, row.metric, row.detail),
                                   kMaxTooltipChars);
        }
        return {};
    }

// PreCheckModel

DataTransferPane::PreCheckModel::PreCheckModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void DataTransferPane::PreCheckModel::setItems(QVector<quesail::PreCheckItem> *items) {
        beginResetModel();
        items_ = items;
        endResetModel();
    }

void DataTransferPane::PreCheckModel::refresh() {
        beginResetModel();
        endResetModel();
    }

quesail::PreCheckItem * DataTransferPane::PreCheckModel::itemAt(int row) {
        if (!items_ || row < 0 || row >= items_->size())
            return nullptr;
        return &(*items_)[row];
    }

const quesail::PreCheckItem * DataTransferPane::PreCheckModel::itemAt(int row) const {
        if (!items_ || row < 0 || row >= items_->size())
            return nullptr;
        return &(*items_)[row];
    }

int DataTransferPane::PreCheckModel::rowCount(const QModelIndex &parent) const {
        return (parent.isValid() || !items_) ? 0 : items_->size();
    }

int DataTransferPane::PreCheckModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 5;
    }

QVariant DataTransferPane::PreCheckModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("检查项"));
        case 1:
            return quesail::trText(QStringLiteral("维度"));
        case 2:
            return quesail::trText(QStringLiteral("结果"));
        case 3:
            return quesail::trText(QStringLiteral("摘要"));
        case 4:
            return quesail::trText(QStringLiteral("可强制忽略"));
        default:
            return {};
        }
    }

QVariant DataTransferPane::PreCheckModel::data(const QModelIndex &index, int role) const {
        const auto *item = itemAt(index.row());
        if (!item)
            return {};
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return item->title;
            case 1:
                return item->category;
            case 2:
                return preCheckSeverityLabel(*item);
            case 3:
                return truncateBounded(item->summary, kMaxDisplayChars);
            case 4:
                if (!item->canForceOverride)
                    return QStringLiteral("-");
                return item->userOverridden ? QStringLiteral("已忽略") : QStringLiteral("支持");
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole && index.column() == 2) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (item->severity == quesail::PreCheckSeverity::Pass)
                return QColor(p.success);
            if (item->severity == quesail::PreCheckSeverity::Warning || item->userOverridden)
                return QColor(p.warning);
            return QColor(p.danger);
        }
        if (role == Qt::ToolTipRole)
            return truncateBounded(item->detail.isEmpty() ? item->summary : item->detail, kMaxTooltipChars);
        return {};
    }

// ObjectPlanModel

DataTransferPane::ObjectPlanModel::ObjectPlanModel(bool compactPreview, QObject *parent)
    : QAbstractTableModel(parent), compactPreview_(compactPreview) {}

void DataTransferPane::ObjectPlanModel::setPlan(quesail::MigrationTaskPlan *plan) {
        plan_ = plan;
        rebuildFilter();
    }

void DataTransferPane::ObjectPlanModel::setFilters(const QString &kindKey, const QString &schemaFilter, const QString &searchText,
                    bool onlySelected, const QString &previewCategory, int stageFilter, bool onlyShowMatches) {
        kindFilter_ = kindKey.trimmed(); schemaFilter_ = schemaFilter.trimmed(); searchFilter_ = searchText.trimmed();
        onlySelected_ = onlySelected; previewCategory_ = previewCategory.trimmed(); stageFilter_ = stageFilter; onlyShowMatches_ = onlyShowMatches;
        rebuildFilter();
    }

void DataTransferPane::ObjectPlanModel::setAllVisibleChecked(bool checked) {
        if (!plan_ || visibleEntries_.isEmpty())
            return;
        for (const auto &entry : visibleEntries_) {
            if (entry.planIndex < 0 || entry.planIndex >= plan_->objects.size())
                continue;
            auto &obj = plan_->objects[entry.planIndex];
            if (entry.isDataRow) {
                obj.migrateData = checked;
            } else if (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size()) {
                obj.subObjects[entry.subIndex].selected = checked;
            } else {
                obj.selected = checked;
                if (obj.kind == quesail::MigrationObjectKind::Table) {
                    obj.migrateData = checked;
                    for (auto &sub : obj.subObjects)
                        sub.selected = checked;
                }
            }
        }
        rebuildFilter();
        if (!visibleEntries_.isEmpty())
            emit dataChanged(index(0, 0), index(visibleEntries_.size() - 1, columnCount() - 1), {Qt::CheckStateRole});
    }

void DataTransferPane::ObjectPlanModel::refreshObjectByKey(const QString &objectKey) {
        const int row = visibleRowForKey(objectKey);
        if (row >= 0)
            emit dataChanged(index(row, 0), index(row, columnCount() - 1));
    }

QString DataTransferPane::ObjectPlanModel::entryKey(const RowEntry &entry) const {
        if (!plan_ || entry.planIndex < 0 || entry.planIndex >= plan_->objects.size())
            return {};
        const auto &obj = plan_->objects[entry.planIndex];
        if (entry.isDataRow)
            return makeTableDataObjectKey(obj.schema, obj.name);
        if (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size())
            return obj.subObjects[entry.subIndex].objectKey;
        return obj.objectKey;
    }

QString DataTransferPane::ObjectPlanModel::entryKeyAtVisibleRow(int row) const {
        if (row < 0 || row >= visibleEntries_.size())
            return {};
        return entryKey(visibleEntries_[row]);
    }

int DataTransferPane::ObjectPlanModel::visibleRowForKey(const QString &objectKey) const {
        if (!plan_ || objectKey.isEmpty())
            return -1;
        for (int row = 0; row < visibleEntries_.size(); ++row) {
            if (entryKey(visibleEntries_[row]) == objectKey)
                return row;
        }
        return -1;
    }

bool DataTransferPane::ObjectPlanModel::isDataRowAtVisibleRow(int row) const {
        return row >= 0 && row < visibleEntries_.size() && visibleEntries_[row].isDataRow;
    }

quesail::TableSubObjectPlan * DataTransferPane::ObjectPlanModel::subObjectAtVisibleRow(int row) {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const auto &entry = visibleEntries_[row];
        if (entry.subIndex < 0 || entry.planIndex < 0 || entry.planIndex >= plan_->objects.size())
            return nullptr;
        auto &subs = plan_->objects[entry.planIndex].subObjects;
        return (entry.subIndex < subs.size()) ? &subs[entry.subIndex] : nullptr;
    }

const quesail::TableSubObjectPlan * DataTransferPane::ObjectPlanModel::subObjectAtVisibleRow(int row) const {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const auto &entry = visibleEntries_[row];
        if (entry.subIndex < 0 || entry.planIndex < 0 || entry.planIndex >= plan_->objects.size())
            return nullptr;
        const auto &subs = plan_->objects[entry.planIndex].subObjects;
        return (entry.subIndex < subs.size()) ? &subs[entry.subIndex] : nullptr;
    }

quesail::MigrationObjectPlan * DataTransferPane::ObjectPlanModel::objectAtVisibleRow(int row) {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const int idx = visibleEntries_[row].planIndex;
        if (idx < 0 || idx >= plan_->objects.size())
            return nullptr;
        return &plan_->objects[idx];
    }

const quesail::MigrationObjectPlan * DataTransferPane::ObjectPlanModel::objectAtVisibleRow(int row) const {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const int idx = visibleEntries_[row].planIndex;
        if (idx < 0 || idx >= plan_->objects.size())
            return nullptr;
        return &plan_->objects[idx];
    }

int DataTransferPane::ObjectPlanModel::totalFlattenedCount() const {
        return allEntriesCount_;
    }

int DataTransferPane::ObjectPlanModel::selectedCount() const {
        if (!plan_)
            return 0;
        int count = 0;
        for (const auto &obj : plan_->objects) {
            if (!obj.selected)
                continue;
            ++count;
            if (obj.kind == quesail::MigrationObjectKind::Table) {
                if (obj.migrateData)
                    ++count;
                for (const auto &sub : obj.subObjects) {
                    if (sub.selected)
                        ++count;
                }
            }
        }
        return count;
    }

qint64 DataTransferPane::ObjectPlanModel::selectedBytes() const {
        if (!plan_)
            return 0;
        qint64 bytes = 0;
        for (const auto &obj : plan_->objects) {
            if (obj.selected && (obj.kind != quesail::MigrationObjectKind::Table || obj.migrateData))
                bytes += qMax<qint64>(0, obj.sizeBytes);
        }
        return bytes;
    }

qint64 DataTransferPane::ObjectPlanModel::selectedRows() const {
        if (!plan_)
            return 0;
        qint64 rows = 0;
        for (const auto &obj : plan_->objects) {
            if (obj.selected && (obj.kind != quesail::MigrationObjectKind::Table || obj.migrateData))
                rows += qMax<qint64>(0, obj.rowCount);
        }
        return rows;
    }

int DataTransferPane::ObjectPlanModel::rowCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : visibleEntries_.size();
    }

int DataTransferPane::ObjectPlanModel::columnCount(const QModelIndex &parent) const {
        if (parent.isValid())
            return 0;
        return compactPreview_ ? 3 : 8;
    }

QVariant DataTransferPane::ObjectPlanModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        if (compactPreview_) {
            switch (section) {
            case 0:
                return quesail::trText(QStringLiteral("对象"));
            case 1:
                return quesail::trText(QStringLiteral("阶段 · 类型"));
            case 2:
                return quesail::trText(QStringLiteral("状态"));
            default:
                return {};
            }
        }
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("迁移"));
        case 1:
            return quesail::trText(QStringLiteral("执行阶段"));
        case 2:
            return QStringLiteral("Schema");
        case 3:
            return quesail::trText(QStringLiteral("源对象名"));
        case 4:
            return quesail::trText(QStringLiteral("类型"));
        case 5:
            return quesail::trText(QStringLiteral("目标名称"));
        case 6:
            return quesail::trText(QStringLiteral("规模 / 归属 / 分片"));
        case 7:
            return quesail::trText(QStringLiteral("DDL 状态"));
        default:
            return {};
        }
    }

Qt::ItemFlags DataTransferPane::ObjectPlanModel::flags(const QModelIndex &index) const {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (!compactPreview_) {
            const auto &entry = visibleEntries_[index.row()];
            if (index.column() == 0)
                base |= Qt::ItemIsUserCheckable;
            else if (index.column() == 5 && !entry.isDataRow)
                base |= Qt::ItemIsEditable;
        }
        return base;
    }

QVariant DataTransferPane::ObjectPlanModel::data(const QModelIndex &index, int role) const {
        if (!plan_ || !index.isValid() || index.row() < 0 || index.row() >= visibleEntries_.size())
            return {};
        const RowEntry &entry = visibleEntries_[index.row()];
        const auto &obj = plan_->objects[entry.planIndex];
        const auto *sub = (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size())
                              ? &obj.subObjects[entry.subIndex]
                              : nullptr;

        const quesail::MigrationObjectKind effKind =
            entry.isDataRow ? quesail::MigrationObjectKind::TableData
                            : (sub ? sub->kind : obj.kind);
        const QString stageText = quesail::migrationStageShortLabel(
            static_cast<quesail::MigrationStage>(qBound(1, entry.stageOrder, 7)));
        const quesail::DdlConversionStatus convStatus =
            sub ? sub->conversionStatus
                : (entry.isDataRow ? quesail::DdlConversionStatus::AutoSuccess : obj.conversionStatus);
        const QString dataTag = QStringLiteral(" [") + quesail::trText(QStringLiteral("数据")) + QLatin1Char(']');
        const QString srcName = entry.isDataRow
                                    ? (obj.name + dataTag)
                                    : (sub ? (obj.name + QLatin1Char('.') + sub->name) : obj.name);
        const QString effTargetObjName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        const QString tgtName = entry.isDataRow
                                    ? (effTargetObjName + dataTag)
                                    : (sub ? (effTargetObjName + QLatin1Char('.') +
                                              (sub->targetName.trimmed().isEmpty() ? sub->name : sub->targetName.trimmed()))
                                           : effTargetObjName);
        const bool isChecked = entry.isDataRow
                                   ? (obj.selected && obj.migrateData)
                                   : (sub ? (obj.selected && sub->selected) : obj.selected);

        if (compactPreview_) {
            if (role == Qt::DecorationRole && index.column() == 0)
                return quesail::ui::objectIcon(objectIconKeyForKind(effKind));
            if (role == Qt::DisplayRole) {
                switch (index.column()) {
                case 0:
                    return obj.schema.isEmpty() ? srcName : (obj.schema + QLatin1Char('.') + srcName);
                case 1:
                    return QStringLiteral("[%1] %2").arg(entry.stageOrder).arg(quesail::migrationObjectKindLabel(effKind));
                case 2:
                    return quesail::ddlConversionStatusLabel(convStatus);
                default:
                    return {};
                }
            }
            if (role == Qt::ForegroundRole && index.column() == 2) {
                const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
                switch (convStatus) {
                case quesail::DdlConversionStatus::AutoSuccess:
                    return QColor(p.success);
                case quesail::DdlConversionStatus::Warning:
                case quesail::DdlConversionStatus::Degradable:
                case quesail::DdlConversionStatus::Skippable:
                    return QColor(p.warning);
                case quesail::DdlConversionStatus::ManualRequired:
                    return QColor(p.danger);
                case quesail::DdlConversionStatus::ManuallyEdited:
                    return QColor(p.accent);
                }
            }
            if (role == Qt::ToolTipRole) {
                return truncateBounded(QStringLiteral("%1 · %2 (%3) · %4")
                                           .arg(stageText, srcName, quesail::migrationObjectKindLabel(effKind),
                                                quesail::ddlConversionStatusLabel(convStatus)),
                                       kMaxTooltipChars);
            }
            return {};
        }

        if (index.column() == 0) {
            if (role == Qt::CheckStateRole)
                return isChecked ? Qt::Checked : Qt::Unchecked;
            return {};
        }
        if (role == Qt::DecorationRole && index.column() == 3)
            return quesail::ui::objectIcon(objectIconKeyForKind(effKind));

        if (role == Qt::DisplayRole || (role == Qt::EditRole && index.column() == 5)) {
            switch (index.column()) {
            case 1:
                return stageText;
            case 2:
                return obj.schema;
            case 3:
                return srcName;
            case 4:
                return quesail::migrationObjectKindLabel(effKind);
            case 5:
                return (sub && role == Qt::EditRole)
                           ? (sub->targetName.trimmed().isEmpty() ? sub->name : sub->targetName.trimmed())
                           : tgtName;
            case 6: {
                if (entry.isDataRow) {
                    QStringList parts;
                    parts << quesail::trText(QStringLiteral("%1 行 · %2"))
                                 .arg(obj.rowCount)
                                 .arg(quesail::formatMigrationBytes(obj.sizeBytes));
                    if (!obj.whereFilter.trimmed().isEmpty())
                        parts << quesail::trText(QStringLiteral("WHERE 过滤"));
                    if (obj.splitChunkCount > 1 && !obj.splitColumn.trimmed().isEmpty())
                        parts << quesail::trText(QStringLiteral("%1 分片")).arg(obj.splitChunkCount);
                    return parts.join(QStringLiteral(" · "));
                }
                if (sub)
                    return quesail::trText(QStringLiteral("所属表：%1")).arg(obj.name);
                if (obj.kind == quesail::MigrationObjectKind::Table)
                    return obj.hasPrimaryKey ? quesail::trText(QStringLiteral("含主键（基础结构与主键）"))
                                             : quesail::trText(QStringLiteral("无主键表"));
                if (!obj.dependsOn.isEmpty())
                    return quesail::trText(QStringLiteral("依赖 %1 项")).arg(obj.dependsOn.size());
                return QStringLiteral("-");
            }
            case 7:
                return quesail::ddlConversionStatusLabel(convStatus);
            default:
                return {};
            }
        }
        if (role == quesail::ui::searchMatchMutedRole) return index.row() >= matchedVisibleCount_;
        if (role == Qt::ForegroundRole && index.column() == 7) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            switch (convStatus) {
            case quesail::DdlConversionStatus::AutoSuccess:
                return QColor(p.success);
            case quesail::DdlConversionStatus::Warning:
            case quesail::DdlConversionStatus::Degradable:
            case quesail::DdlConversionStatus::Skippable:
                return QColor(p.warning);
            case quesail::DdlConversionStatus::ManualRequired:
                return QColor(p.danger);
            case quesail::DdlConversionStatus::ManuallyEdited:
                return QColor(p.accent);
            }
        }
        if (role == Qt::ToolTipRole) {
            QString tip = QStringLiteral("[%1] %2.%3 → %4 (%5)")
                              .arg(stageText, obj.schema, srcName, tgtName,
                                   quesail::migrationObjectKindLabel(effKind));
            if (!sub && !entry.isDataRow && !obj.dependsOn.isEmpty())
                tip += quesail::trText(QStringLiteral("\n依赖：%1")).arg(obj.dependsOn.join(QStringLiteral(", ")));
            const QStringList &notes = sub ? sub->conversionNotes : obj.conversionNotes;
            if (!notes.isEmpty())
                tip += quesail::trText(QStringLiteral("\n说明：%1")).arg(notes.join(QStringLiteral("；")));
            return truncateBounded(tip, kMaxTooltipChars);
        }
        return {};
    }

bool DataTransferPane::ObjectPlanModel::setData(const QModelIndex &index, const QVariant &value, int role) {
        if (compactPreview_ || !plan_ || !index.isValid() ||
            index.row() < 0 || index.row() >= visibleEntries_.size())
            return false;
        const RowEntry entry = visibleEntries_[index.row()];
        auto &obj = plan_->objects[entry.planIndex];

        if (index.column() == 0 && role == Qt::CheckStateRole) {
            const bool checked = (value.toInt() == Qt::Checked);
            if (entry.isDataRow) {
                if (checked && !obj.selected)
                    obj.selected = true;
                if (obj.migrateData == checked)
                    return false;
                obj.migrateData = checked;
            } else if (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size()) {
                if (checked && !obj.selected)
                    obj.selected = true;
                if (obj.subObjects[entry.subIndex].selected == checked)
                    return false;
                obj.subObjects[entry.subIndex].selected = checked;
            } else {
                if (obj.selected == checked)
                    return false;
                obj.selected = checked;
                if (obj.kind == quesail::MigrationObjectKind::Table) {
                    obj.migrateData = checked;
                    for (auto &sub : obj.subObjects)
                        sub.selected = checked;
                }
            }
            emit dataChanged(index, index, {Qt::CheckStateRole});
            if (entry.subIndex < 0 && !entry.isDataRow && obj.kind == quesail::MigrationObjectKind::Table) {
                if (!visibleEntries_.isEmpty())
                    emit dataChanged(this->index(0, 0), this->index(visibleEntries_.size() - 1, 0), {Qt::CheckStateRole});
            }
            return true;
        }
        if (index.column() == 5 && role == Qt::EditRole && !entry.isDataRow) {
            const QString updated = value.toString().trimmed();
            if (updated.isEmpty())
                return false;
            if (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size()) {
                auto &sub = obj.subObjects[entry.subIndex];
                if (updated == sub.targetName)
                    return false;
                sub.targetName = updated;
                emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
                return true;
            }
            if (updated == obj.targetName)
                return false;
            obj.targetName = updated;
            obj.tablePlan.targetTable.object = updated;
            obj.tablePlan.targetTable.name = updated;
            obj.tablePlan.targetDefinition.node.object = updated;
            obj.tablePlan.targetDefinition.node.name = updated;
            emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
            return true;
        }
        return false;
    }

void DataTransferPane::ObjectPlanModel::rebuildFilter() {
        beginResetModel();
        visibleEntries_.clear();
        allEntriesCount_ = 0;
        if (plan_) {
            QVector<RowEntry> allRows;
            allRows.reserve(plan_->objects.size() * 3);
            for (int i = 0; i < plan_->objects.size(); ++i) {
                const auto &obj = plan_->objects[i];
                allRows.push_back({i, -1, false, quesail::migrationStageOrder(obj.kind)});
                if (obj.kind == quesail::MigrationObjectKind::Table) {
                    allRows.push_back({i, -1, true, static_cast<int>(quesail::MigrationStage::TableData)});
                    for (int s = 0; s < obj.subObjects.size(); ++s) {
                        allRows.push_back({i, s, false, static_cast<int>(quesail::MigrationStage::ForeignKeysAndIndexes)});
                    }
                }
            }
            allEntriesCount_ = allRows.size();
            std::stable_sort(allRows.begin(), allRows.end(), [&](const RowEntry &a, const RowEntry &b) {
                if (a.stageOrder != b.stageOrder)
                    return a.stageOrder < b.stageOrder;
                if (a.stageOrder == static_cast<int>(quesail::MigrationStage::ForeignKeysAndIndexes) &&
                    a.subIndex >= 0 && b.subIndex >= 0) {
                    const auto &subA = plan_->objects[a.planIndex].subObjects[a.subIndex];
                    const auto &subB = plan_->objects[b.planIndex].subObjects[b.subIndex];
                    auto rankSub = [](const quesail::TableSubObjectPlan &s) {
                        if (s.kind == quesail::MigrationObjectKind::Index)
                            return s.unique ? 0 : 1;
                        if (s.kind == quesail::MigrationObjectKind::Constraint)
                            return 2;
                        return 3;
                    };
                    if (rankSub(subA) != rankSub(subB))
                        return rankSub(subA) < rankSub(subB);
                }
                return false;
            });

            const auto part = quesail::ui::partitionMatchedIndices(int(allRows.size()), !searchFilter_.isEmpty(), onlyShowMatches_,
                [&](int rIdx) {
                    const RowEntry &entry = allRows.at(rIdx);
                    const auto &obj = plan_->objects[entry.planIndex];
                    const auto *sub = (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size()) ? &obj.subObjects[entry.subIndex] : nullptr;
                    const bool effSelected = entry.isDataRow ? (obj.selected && obj.migrateData) : (sub ? (obj.selected && sub->selected) : obj.selected);
                    const quesail::MigrationObjectKind effKind = entry.isDataRow ? quesail::MigrationObjectKind::TableData : (sub ? sub->kind : obj.kind);
                    const quesail::DdlConversionStatus convStatus = sub ? sub->conversionStatus : (entry.isDataRow ? quesail::DdlConversionStatus::AutoSuccess : obj.conversionStatus);
                    if (onlySelected_ && !effSelected) return false;
                    if (stageFilter_ > 0 && entry.stageOrder != stageFilter_) return false;
                    if (!schemaFilter_.isEmpty() && obj.schema.compare(schemaFilter_, Qt::CaseInsensitive) != 0) return false;
                    if (!kindFilter_.isEmpty() && quesail::migrationObjectKindKey(effKind) != kindFilter_) return false;
                    if (!previewCategory_.isEmpty()) {
                        if (previewCategory_.startsWith(QLatin1String("stage"))) {
                            const int wantStage = previewCategory_.mid(5).toInt();
                            if (wantStage > 0 && entry.stageOrder != wantStage) return false;
                        } else if (previewCategory_ == QLatin1String("attention")) {
                            if (convStatus != quesail::DdlConversionStatus::Warning && convStatus != quesail::DdlConversionStatus::Degradable &&
                                convStatus != quesail::DdlConversionStatus::Skippable && convStatus != quesail::DdlConversionStatus::ManualRequired) return false;
                        }
                    }
                    return true;
                },
                [&](int rIdx) {
                    const RowEntry &entry = allRows.at(rIdx);
                    const auto &obj = plan_->objects[entry.planIndex];
                    const auto *sub = (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size()) ? &obj.subObjects[entry.subIndex] : nullptr;
                    const QString effName = entry.isDataRow ? quesail::trText(QStringLiteral("%1 [数据]")).arg(obj.name) : (sub ? (obj.name + QLatin1Char('.') + sub->name) : obj.name);
                    const QString effTgt = sub ? sub->targetName : obj.targetName;
                    return effName.contains(searchFilter_, Qt::CaseInsensitive) || effTgt.contains(searchFilter_, Qt::CaseInsensitive) || obj.schema.contains(searchFilter_, Qt::CaseInsensitive);
                });
            matchedVisibleCount_ = part.matchedCount;
            visibleEntries_.reserve(part.ordered.size());
            for (int rIdx : part.ordered) visibleEntries_.push_back(allRows.at(rIdx));
        } else {
            matchedVisibleCount_ = 0;
        }
        endResetModel();
    }

// ColumnMappingModel

DataTransferPane::ColumnMappingModel::ColumnMappingModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void DataTransferPane::ColumnMappingModel::setObjectPlan(quesail::MigrationObjectPlan *obj, const quesail::ConnectionProfile *targetProfile) {
        beginResetModel();
        obj_ = obj;
        targetProfile_ = targetProfile;
        endResetModel();
    }

int DataTransferPane::ColumnMappingModel::rowCount(const QModelIndex &parent) const {
        if (parent.isValid() || !obj_)
            return 0;
        return obj_->tablePlan.columnMappings.size();
    }

int DataTransferPane::ColumnMappingModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 6;
    }

QVariant DataTransferPane::ColumnMappingModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("源字段名"));
        case 1:
            return quesail::trText(QStringLiteral("目标字段名"));
        case 2:
            return quesail::trText(QStringLiteral("源类型"));
        case 3:
            return quesail::trText(QStringLiteral("目标类型"));
        case 4:
            return quesail::trText(QStringLiteral("可空"));
        case 5:
            return quesail::trText(QStringLiteral("主键"));
        default:
            return {};
        }
    }

Qt::ItemFlags DataTransferPane::ColumnMappingModel::flags(const QModelIndex &index) const {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if ((index.column() == 1 || index.column() == 3) && obj_)
            base |= Qt::ItemIsEditable;
        return base;
    }

QVariant DataTransferPane::ColumnMappingModel::data(const QModelIndex &index, int role) const {
        if (!index.isValid() || !obj_ || index.row() < 0 || index.row() >= obj_->tablePlan.columnMappings.size())
            return {};
        const auto &col = obj_->tablePlan.columnMappings[index.row()];
        const QString effTargetName = col.effectiveTargetColumnName();
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case 0:
                return col.columnName;
            case 1:
                return effTargetName;
            case 2:
                return col.sourceType;
            case 3:
                return col.targetType;
            case 4:
                return col.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL");
            case 5:
                return col.primaryKey > 0 ? QStringLiteral("PK(%1)").arg(col.primaryKey) : QStringLiteral("-");
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (index.column() == 1 && effTargetName != col.columnName)
                return QColor(p.accent);
            if (index.column() == 3 && col.sourceType.compare(col.targetType, Qt::CaseInsensitive) != 0)
                return QColor(p.accent);
            if (index.column() == 5 && col.primaryKey == 0)
                return QColor(p.textMuted);
        }
        if (role == Qt::ToolTipRole) {
            const QString namePart = (effTargetName != col.columnName)
                                         ? QStringLiteral("%1 → %2").arg(col.columnName, effTargetName)
                                         : col.columnName;
            return truncateBounded(QStringLiteral("%1: %2 → %3").arg(namePart, col.sourceType, col.targetType),
                                   kMaxTooltipChars);
        }
        return {};
    }

bool DataTransferPane::ColumnMappingModel::setData(const QModelIndex &index, const QVariant &value, int role) {
        if (!obj_ || role != Qt::EditRole)
            return false;
        if (index.row() < 0 || index.row() >= obj_->tablePlan.columnMappings.size())
            return false;

        auto &col = obj_->tablePlan.columnMappings[index.row()];
        if (index.column() == 1) {
            const QString updated = value.toString().trimmed();
            const QString nextTarget = updated.isEmpty() ? col.columnName : updated;
            const QString prevTarget = col.effectiveTargetColumnName();
            if (prevTarget == nextTarget)
                return false;

            col.targetColumnName = (nextTarget == col.columnName) ? QString{} : nextTarget;
            const QString effectiveTarget = col.effectiveTargetColumnName();
            if (index.row() < obj_->tablePlan.targetDefinition.columns.size())
                obj_->tablePlan.targetDefinition.columns[index.row()].name = effectiveTarget;

            for (auto &tobj : obj_->tablePlan.targetDefinition.objects) {
                bool objColsChanged = false;
                for (QString &c : tobj.columns) {
                    if (c == prevTarget || c == col.columnName) {
                        c = effectiveTarget;
                        objColsChanged = true;
                    }
                }
                if (objColsChanged && tobj.kind == quesail::TableObjectKind::Index &&
                    !tobj.columns.isEmpty() && targetProfile_) {
                    bool simpleList = tobj.expression.trimmed().isEmpty();
                    if (!simpleList) {
                        try {
                            simpleList = (quesail::parseIdentifierList(tobj.expression, targetProfile_->driver).size() ==
                                          tobj.columns.size());
                        } catch (const std::exception &) {
                            simpleList = false;
                        }
                    }
                    if (simpleList)
                        tobj.expression = quesail::formatIdentifierList(tobj.columns, targetProfile_->driver);
                }
            }
            for (QString &pk : obj_->primaryKeyColumns) {
                if (pk == prevTarget || pk == col.columnName)
                    pk = effectiveTarget;
            }

            regenerateTargetDdl();
            emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
            return true;
        }

        if (index.column() == 3) {
            const QString updated = value.toString().trimmed();
            if (updated.isEmpty() || col.targetType == updated)
                return false;

            col.targetType = updated;
            if (index.row() < obj_->tablePlan.targetDefinition.columns.size())
                obj_->tablePlan.targetDefinition.columns[index.row()].type = updated;

            regenerateTargetDdl();
            emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
            return true;
        }

        return false;
    }

void DataTransferPane::ColumnMappingModel::regenerateTargetDdl() {
        if (!obj_ || !targetProfile_)
            return;
        try {
            obj_->splitDdl = quesail::buildSplitTableDdl(*targetProfile_, obj_->tablePlan.targetDefinition);
            const QString regenerated = quesail::createTableSql(*targetProfile_, obj_->tablePlan.targetDefinition);
            obj_->tablePlan.createTableDdl = regenerated;
            if (!obj_->manuallyEdited) {
                const QString stage2Ddl = displayTargetDdlForObject(*obj_);
                obj_->convertedDdl = stage2Ddl.isEmpty() ? regenerated : stage2Ddl;
            }
        } catch (const std::exception &) {
        }
    }

// AiChangesModel

DataTransferPane::AiChangesModel::AiChangesModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void DataTransferPane::AiChangesModel::setChanges(QVector<quesail::AiConversionChange> *changes) {
        beginResetModel();
        changes_ = changes;
        endResetModel();
    }

int DataTransferPane::AiChangesModel::rowCount(const QModelIndex &parent) const {
        return (parent.isValid() || !changes_) ? 0 : changes_->size();
    }

int DataTransferPane::AiChangesModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 4;
    }

QVariant DataTransferPane::AiChangesModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("采纳"));
        case 1:
            return quesail::trText(QStringLiteral("原方言片段"));
        case 2:
            return quesail::trText(QStringLiteral("目标方言片段"));
        case 3:
            return quesail::trText(QStringLiteral("转换原因"));
        default:
            return {};
        }
    }

Qt::ItemFlags DataTransferPane::AiChangesModel::flags(const QModelIndex &index) const {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

QVariant DataTransferPane::AiChangesModel::data(const QModelIndex &index, int role) const {
        if (!index.isValid() || !changes_ || index.row() < 0 || index.row() >= changes_->size())
            return {};
        const auto &ch = (*changes_)[index.row()];
        if (index.column() == 0) {
            if (role == Qt::CheckStateRole)
                return ch.accepted ? Qt::Checked : Qt::Unchecked;
            return {};
        }
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 1:
                return truncateBounded(ch.sourceSnippet, 160);
            case 2:
                return truncateBounded(ch.targetSnippet, 160);
            case 3:
                return truncateBounded(ch.reason, kMaxDisplayChars);
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole) {
            return truncateBounded(quesail::trText(QStringLiteral("原片段：\n%1\n\n目标片段：\n%2\n\n原因：%3"))
                                       .arg(ch.sourceSnippet, ch.targetSnippet, ch.reason),
                                   kMaxTooltipChars);
        }
        return {};
    }

bool DataTransferPane::AiChangesModel::setData(const QModelIndex &index, const QVariant &value, int role) {
        if (!changes_ || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        if (index.row() < 0 || index.row() >= changes_->size())
            return false;
        const bool checked = (value.toInt() == Qt::Checked);
        if ((*changes_)[index.row()].accepted == checked)
            return false;
        (*changes_)[index.row()].accepted = checked;
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

// ErrorQueueModel

DataTransferPane::ErrorQueueModel::ErrorQueueModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void DataTransferPane::ErrorQueueModel::setErrors(QVector<quesail::MigrationErrorRecord> *errors) {
        errors_ = errors;
        checkedKeys_.clear();
        if (errors_) {
            for (const auto &e : *errors_) {
                if (!e.resolvedManually)
                    checkedKeys_.insert(e.objectKey);
            }
        }
        rebuildFilter();
    }

void DataTransferPane::ErrorQueueModel::setFilters(int categoryValue, const QString &kindKey, const QString &searchText) {
        categoryFilter_ = categoryValue;
        kindFilter_ = kindKey.trimmed();
        searchFilter_ = searchText.trimmed();
        rebuildFilter();
    }

void DataTransferPane::ErrorQueueModel::refresh() {
        rebuildFilter();
    }

quesail::MigrationErrorRecord * DataTransferPane::ErrorQueueModel::errorAtVisibleRow(int row) {
        if (!errors_ || row < 0 || row >= visibleIndices_.size())
            return nullptr;
        const int idx = visibleIndices_[row];
        return (idx >= 0 && idx < errors_->size()) ? &(*errors_)[idx] : nullptr;
    }

const quesail::MigrationErrorRecord * DataTransferPane::ErrorQueueModel::errorAtVisibleRow(int row) const {
        if (!errors_ || row < 0 || row >= visibleIndices_.size())
            return nullptr;
        const int idx = visibleIndices_[row];
        return (idx >= 0 && idx < errors_->size()) ? &(*errors_)[idx] : nullptr;
    }

int DataTransferPane::ErrorQueueModel::visibleRowForObject(const QString &schema, const QString &name) const {
        if (!errors_)
            return -1;
        for (int row = 0; row < visibleIndices_.size(); ++row) {
            const auto &e = (*errors_)[visibleIndices_[row]];
            if (e.objectName.compare(name, Qt::CaseInsensitive) == 0 &&
                (schema.isEmpty() || e.schema.compare(schema, Qt::CaseInsensitive) == 0)) {
                return row;
            }
        }
        return -1;
    }

QSet<QString> DataTransferPane::ErrorQueueModel::checkedObjectKeys() const {
        QSet<QString> out;
        if (!errors_)
            return out;
        for (const int idx : visibleIndices_) {
            const auto &e = (*errors_)[idx];
            if (checkedKeys_.contains(e.objectKey) && !e.resolvedManually)
                out.insert(e.objectKey);
        }
        return out;
    }

int DataTransferPane::ErrorQueueModel::rowCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : visibleIndices_.size();
    }

int DataTransferPane::ErrorQueueModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 7;
    }

QVariant DataTransferPane::ErrorQueueModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("选择"));
        case 1:
            return quesail::trText(QStringLiteral("对象"));
        case 2:
            return quesail::trText(QStringLiteral("类型"));
        case 3:
            return quesail::trText(QStringLiteral("阶段"));
        case 4:
            return quesail::trText(QStringLiteral("错误分类"));
        case 5:
            return quesail::trText(QStringLiteral("重试"));
        case 6:
            return quesail::trText(QStringLiteral("状态 / 错误摘要"));
        default:
            return {};
        }
    }

Qt::ItemFlags DataTransferPane::ErrorQueueModel::flags(const QModelIndex &index) const {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

QVariant DataTransferPane::ErrorQueueModel::data(const QModelIndex &index, int role) const {
        const auto *err = errorAtVisibleRow(index.row());
        if (!err)
            return {};
        if (index.column() == 0) {
            if (role == Qt::CheckStateRole)
                return checkedKeys_.contains(err->objectKey) ? Qt::Checked : Qt::Unchecked;
            return {};
        }
        if (role == Qt::DecorationRole && index.column() == 1)
            return quesail::ui::objectIcon(objectIconKeyForKind(err->kind));
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 1:
                return err->schema.isEmpty() ? err->objectName : (err->schema + QLatin1Char('.') + err->objectName);
            case 2:
                return quesail::migrationObjectKindLabel(err->kind);
            case 3:
                return quesail::migrationPhaseLabel(err->phase);
            case 4:
                return quesail::migrationErrorCategoryLabel(err->category);
            case 5:
                return err->retryCount;
            case 6:
                return errorStatusDisplay(*err);
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole && (index.column() == 4 || index.column() == 6)) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            return err->resolvedManually ? QColor(p.success) : QColor(p.danger);
        }
        if (role == Qt::ToolTipRole) {
            return truncateBounded(quesail::trText(QStringLiteral("%1.%2 [%3 / %4]\n%5\n建议：%6"))
                                       .arg(err->schema, err->objectName,
                                            quesail::migrationPhaseLabel(err->phase),
                                            quesail::migrationErrorCategoryLabel(err->category),
                                            err->rawMessage, err->suggestedAction),
                                   kMaxTooltipChars);
        }
        return {};
    }

bool DataTransferPane::ErrorQueueModel::setData(const QModelIndex &index, const QVariant &value, int role) {
        const auto *err = errorAtVisibleRow(index.row());
        if (!err || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const bool checked = (value.toInt() == Qt::Checked);
        if (checked)
            checkedKeys_.insert(err->objectKey);
        else
            checkedKeys_.remove(err->objectKey);
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

void DataTransferPane::ErrorQueueModel::rebuildFilter() {
        beginResetModel();
        visibleIndices_.clear();
        if (errors_) {
            for (int i = 0; i < errors_->size(); ++i) {
                const auto &e = (*errors_)[i];
                if (categoryFilter_ >= 0 && static_cast<int>(e.category) != categoryFilter_)
                    continue;
                if (!kindFilter_.isEmpty() && quesail::migrationObjectKindKey(e.kind) != kindFilter_)
                    continue;
                if (!searchFilter_.isEmpty()) {
                    const bool hit = e.objectName.contains(searchFilter_, Qt::CaseInsensitive) ||
                                     e.schema.contains(searchFilter_, Qt::CaseInsensitive) ||
                                     e.rawMessage.contains(searchFilter_, Qt::CaseInsensitive) ||
                                     e.errorCode.contains(searchFilter_, Qt::CaseInsensitive);
                    if (!hit)
                        continue;
                }
                visibleIndices_.push_back(i);
            }
        }
        endResetModel();
    }

// VerificationTableModel

DataTransferPane::VerificationTableModel::VerificationTableModel(Mode mode, QObject *parent)
    : QAbstractTableModel(parent), mode_(mode) {}

void DataTransferPane::VerificationTableModel::setDataFromVerification(const quesail::PostMigrationVerification &ver) {
        beginResetModel();
        objectCounts_ = ver.objectCounts;
        rowCounts_ = ver.rowCounts;
        routines_ = ver.routineChecks;
        samples_ = ver.sampledDiffs;
        foreignKeys_ = ver.foreignKeyChecks;
        endResetModel();
    }

void DataTransferPane::VerificationTableModel::clear() {
        beginResetModel();
        objectCounts_.clear();
        rowCounts_.clear();
        routines_.clear();
        samples_.clear();
        foreignKeys_.clear();
        endResetModel();
    }

QPair<QString, QString> DataTransferPane::VerificationTableModel::schemaAndNameAt(int row) const {
        if (mode_ == Mode::RowCounts && row >= 0 && row < rowCounts_.size())
            return {rowCounts_[row].schema, rowCounts_[row].tableName};
        if (mode_ == Mode::Routines && row >= 0 && row < routines_.size())
            return {routines_[row].schema, routines_[row].objectName};
        if (mode_ == Mode::SampledDiffs && row >= 0 && row < samples_.size())
            return {samples_[row].schema, samples_[row].tableName};
        if (mode_ == Mode::ForeignKeys && row >= 0 && row < foreignKeys_.size())
            return {foreignKeys_[row].schema, foreignKeys_[row].tableName};
        return {};
    }

const quesail::SampledDataDiff * DataTransferPane::VerificationTableModel::sampleDiffAtRow(int row) const {
        if (mode_ != Mode::SampledDiffs || row < 0 || row >= samples_.size())
            return nullptr;
        return &samples_[row];
    }

int DataTransferPane::VerificationTableModel::rowCount(const QModelIndex &parent) const {
        if (parent.isValid())
            return 0;
        switch (mode_) {
        case Mode::ObjectCounts:
            return objectCounts_.size();
        case Mode::RowCounts:
            return rowCounts_.size();
        case Mode::Routines:
            return routines_.size();
        case Mode::SampledDiffs:
            return samples_.size();
        case Mode::ForeignKeys:
            return foreignKeys_.size();
        }
        return 0;
    }

int DataTransferPane::VerificationTableModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 5;
    }

QVariant DataTransferPane::VerificationTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (mode_) {
        case Mode::ObjectCounts:
            switch (section) {
            case 0:
                return quesail::trText(QStringLiteral("对象类型"));
            case 1:
                return quesail::trText(QStringLiteral("源库数量"));
            case 2:
                return quesail::trText(QStringLiteral("目标库数量"));
            case 3:
                return quesail::trText(QStringLiteral("差值"));
            case 4:
                return quesail::trText(QStringLiteral("校验结果"));
            default:
                return {};
            }
        case Mode::RowCounts:
            switch (section) {
            case 0:
                return QStringLiteral("Schema");
            case 1:
                return quesail::trText(QStringLiteral("表名"));
            case 2:
                return quesail::trText(QStringLiteral("源表行数"));
            case 3:
                return quesail::trText(QStringLiteral("目标表行数"));
            case 4:
                return quesail::trText(QStringLiteral("一致性"));
            default:
                return {};
            }
        case Mode::Routines:
            switch (section) {
            case 0:
                return QStringLiteral("Schema");
            case 1:
                return quesail::trText(QStringLiteral("对象名"));
            case 2:
                return quesail::trText(QStringLiteral("类型"));
            case 3:
                return quesail::trText(QStringLiteral("编译状态"));
            case 4:
                return quesail::trText(QStringLiteral("状态详情"));
            default:
                return {};
            }
        case Mode::SampledDiffs:
            switch (section) {
            case 0:
                return QStringLiteral("Schema");
            case 1:
                return quesail::trText(QStringLiteral("表名"));
            case 2:
                return quesail::trText(QStringLiteral("抽样行数"));
            case 3:
                return quesail::trText(QStringLiteral("不一致行数"));
            case 4:
                return quesail::trText(QStringLiteral("差异示例"));
            default:
                return {};
            }
        case Mode::ForeignKeys:
            switch (section) {
            case 0:
                return QStringLiteral("Schema");
            case 1:
                return quesail::trText(QStringLiteral("表名"));
            case 2:
                return quesail::trText(QStringLiteral("外键约束名"));
            case 3:
                return quesail::trText(QStringLiteral("引用表"));
            case 4:
                return quesail::trText(QStringLiteral("目标端状态"));
            default:
                return {};
            }
        }
        return {};
    }

QVariant DataTransferPane::VerificationTableModel::data(const QModelIndex &index, int role) const {
        if (!index.isValid() || index.row() < 0)
            return {};
        const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        switch (mode_) {
        case Mode::ObjectCounts: {
            if (index.row() >= objectCounts_.size())
                return {};
            const auto &c = objectCounts_[index.row()];
            const int diff = c.targetCount - c.sourceCount;
            if (role == Qt::DisplayRole) {
                switch (index.column()) {
                case 0:
                    return quesail::migrationObjectKindLabel(c.kind);
                case 1:
                    return c.sourceCount;
                case 2:
                    return c.targetCount;
                case 3:
                    return diff;
                case 4:
                    return diff == 0 ? QStringLiteral("一致") : QStringLiteral("存在差异");
                default:
                    return {};
                }
            }
            if (role == Qt::ForegroundRole && index.column() == 4)
                return QColor(diff == 0 ? p.success : p.warning);
            return {};
        }
        case Mode::RowCounts: {
            if (index.row() >= rowCounts_.size())
                return {};
            const auto &r = rowCounts_[index.row()];
            if (role == Qt::DisplayRole) {
                switch (index.column()) {
                case 0:
                    return r.schema;
                case 1:
                    return r.tableName;
                case 2:
                    return r.sourceRows;
                case 3:
                    return r.targetRows;
                case 4:
                    return r.matched ? QStringLiteral("通过") : QStringLiteral("不一致");
                default:
                    return {};
                }
            }
            if (role == Qt::ForegroundRole && index.column() == 4)
                return QColor(r.matched ? p.success : p.danger);
            return {};
        }
        case Mode::Routines: {
            if (index.row() >= routines_.size())
                return {};
            const auto &r = routines_[index.row()];
            if (role == Qt::DisplayRole) {
                switch (index.column()) {
                case 0:
                    return r.schema;
                case 1:
                    return r.objectName;
                case 2:
                    return quesail::migrationObjectKindLabel(r.kind);
                case 3:
                    return r.valid ? QStringLiteral("有效") : QStringLiteral("无效");
                case 4:
                    return truncateBounded(r.statusText, kMaxDisplayChars);
                default:
                    return {};
                }
            }
            if (role == Qt::ForegroundRole && index.column() == 3)
                return QColor(r.valid ? p.success : p.danger);
            if (role == Qt::ToolTipRole)
                return truncateBounded(r.statusText, kMaxTooltipChars);
            return {};
        }
        case Mode::SampledDiffs: {
            if (index.row() >= samples_.size())
                return {};
            const auto &s = samples_[index.row()];
            if (role == Qt::DisplayRole) {
                switch (index.column()) {
                case 0:
                    return s.schema;
                case 1:
                    return s.tableName;
                case 2:
                    return s.sampledRows;
                case 3:
                    return s.mismatchedRows;
                case 4:
                    return s.mismatchExamples.isEmpty()
                               ? QStringLiteral("完全一致")
                               : truncateBounded(s.mismatchExamples.join(QStringLiteral("；")), kMaxDisplayChars);
                default:
                    return {};
                }
            }
            if (role == Qt::ForegroundRole && index.column() == 3)
                return QColor(s.mismatchedRows == 0 ? p.success : p.danger);
            if (role == Qt::ToolTipRole && !s.mismatchExamples.isEmpty())
                return truncateBounded(s.mismatchExamples.join(QStringLiteral("\n")), kMaxTooltipChars);
            return {};
        }
        case Mode::ForeignKeys: {
            if (index.row() >= foreignKeys_.size())
                return {};
            const auto &fk = foreignKeys_[index.row()];
            if (role == Qt::DisplayRole) {
                switch (index.column()) {
                case 0:
                    return fk.schema;
                case 1:
                    return fk.tableName;
                case 2:
                    return fk.constraintName;
                case 3:
                    return fk.referenceTable;
                case 4:
                    if (!fk.detail.isEmpty())
                        return truncateBounded(fk.detail, kMaxDisplayChars);
                    return fk.existsInTarget ? QStringLiteral("已就绪") : QStringLiteral("缺失");
                default:
                    return {};
                }
            }
            if (role == Qt::ForegroundRole && index.column() == 4)
                return QColor(fk.existsInTarget ? p.success : p.danger);
            if (role == Qt::ToolTipRole) {
                return truncateBounded(QStringLiteral("%1.%2 · %3 -> %4\n%5")
                                           .arg(fk.schema, fk.tableName, fk.constraintName, fk.referenceTable,
                                                fk.detail.isEmpty()
                                                    ? (fk.existsInTarget ? QStringLiteral("外键约束已存在")
                                                                         : QStringLiteral("目标端缺少此外键约束"))
                                                    : fk.detail),
                                       kMaxTooltipChars);
            }
            return {};
        }
        }
        return {};
    }

// ReportObjectModel

DataTransferPane::ReportObjectModel::ReportObjectModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void DataTransferPane::ReportObjectModel::setObjects(QVector<quesail::MigrationObjectResult> objects) {
        objects_ = std::move(objects);
        indexByKey_.clear();
        indexByKey_.reserve(objects_.size());
        for (int i = 0; i < objects_.size(); ++i) {
            if (!objects_[i].objectKey.isEmpty())
                indexByKey_.insert(objects_[i].objectKey, i);
        }
        rebuildFilter();
    }

void DataTransferPane::ReportObjectModel::setAllObjects(QVector<quesail::MigrationObjectResult> objects) {
        setObjects(std::move(objects));
    }

void DataTransferPane::ReportObjectModel::upsertObject(const quesail::MigrationObjectResult &item) {
        int existingIdx = -1;
        if (!item.objectKey.isEmpty())
            existingIdx = indexByKey_.value(item.objectKey, -1);
        if (existingIdx < 0) {
            for (int i = 0; i < objects_.size(); ++i) {
                const auto &o = objects_[i];
                if ((!item.objectKey.isEmpty() && o.objectKey == item.objectKey) ||
                    (o.objectKey.isEmpty() && o.kind == item.kind &&
                     o.schema.compare(item.schema, Qt::CaseInsensitive) == 0 &&
                     o.objectName.compare(item.objectName, Qt::CaseInsensitive) == 0)) {
                    existingIdx = i;
                    break;
                }
            }
        }

        if (existingIdx >= 0) {
            objects_[existingIdx] = item;
            if (!item.objectKey.isEmpty())
                indexByKey_.insert(item.objectKey, existingIdx);
            if (matchesFilter(item)) {
                for (int visRow = 0; visRow < visibleIndices_.size(); ++visRow) {
                    if (visibleIndices_[visRow] == existingIdx) {
                        emit dataChanged(index(visRow, 0), index(visRow, columnCount() - 1));
                        return;
                    }
                }
            }
            rebuildFilter();
            return;
        }

        const int newIdx = objects_.size();
        objects_.push_back(item);
        if (!item.objectKey.isEmpty())
            indexByKey_.insert(item.objectKey, newIdx);
        rebuildFilter();
    }

const quesail::MigrationObjectResult * DataTransferPane::ReportObjectModel::objectAtVisibleRow(int row) const {
        if (row < 0 || row >= visibleIndices_.size())
            return nullptr;
        const int idx = visibleIndices_[row];
        return (idx >= 0 && idx < objects_.size()) ? &objects_[idx] : nullptr;
    }

int DataTransferPane::ReportObjectModel::totalCount() const {
        return objects_.size();
    }

int DataTransferPane::ReportObjectModel::completedCount() const {
        int done = 0;
        for (const auto &o : objects_) {
            if (o.status != QLatin1String("pending") && o.status != QLatin1String("running"))
                ++done;
        }
        return done;
    }

void DataTransferPane::ReportObjectModel::setFilters(const QString &kindKey, const QString &statusFilter, const QString &searchText) {
        kindFilter_ = kindKey.trimmed();
        statusFilter_ = statusFilter.trimmed();
        searchFilter_ = searchText.trimmed();
        rebuildFilter();
    }

int DataTransferPane::ReportObjectModel::rowCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : visibleIndices_.size();
    }

int DataTransferPane::ReportObjectModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 8;
    }

QVariant DataTransferPane::ReportObjectModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0:
            return quesail::trText(QStringLiteral("执行阶段"));
        case 1:
            return QStringLiteral("Schema");
        case 2:
            return quesail::trText(QStringLiteral("源对象"));
        case 3:
            return quesail::trText(QStringLiteral("目标对象"));
        case 4:
            return quesail::trText(QStringLiteral("类型"));
        case 5:
            return quesail::trText(QStringLiteral("状态"));
        case 6:
            return quesail::trText(QStringLiteral("源 / 迁移 / 目标行数"));
        case 7:
            return quesail::trText(QStringLiteral("耗时 / 说明"));
        default:
            return {};
        }
    }

QVariant DataTransferPane::ReportObjectModel::data(const QModelIndex &index, int role) const {
        if (!index.isValid() || index.row() < 0 || index.row() >= visibleIndices_.size())
            return {};
        const auto &item = objects_[visibleIndices_[index.row()]];
        const quesail::MigrationStage effStage =
            item.stageOrder > 0
                ? static_cast<quesail::MigrationStage>(qBound(1, item.stageOrder, 7))
                : quesail::migrationStageForKind(item.kind);
        if (role == Qt::DecorationRole && index.column() == 2)
            return quesail::ui::objectIcon(objectIconKeyForKind(item.kind));
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return quesail::migrationStageShortLabel(effStage);
            case 1:
                return item.schema;
            case 2:
                return item.objectName;
            case 3:
                return item.targetName.isEmpty() ? item.objectName : item.targetName;
            case 4:
                return quesail::migrationObjectKindLabel(item.kind);
            case 5:
                return (item.status == QLatin1String("skipped") && !item.incompatibilityCategory.trimmed().isEmpty())
                           ? quesail::trText(QStringLiteral("已跳过 · %1")).arg(item.incompatibilityCategory.trimmed())
                           : resultStatusLabel(item.status);
            case 6:
                return (item.kind == quesail::MigrationObjectKind::Table ||
                        item.kind == quesail::MigrationObjectKind::TableData)
                           ? QStringLiteral("%1 / %2 / %3")
                                 .arg(item.sourceRows)
                                 .arg(item.migratedRows)
                                 .arg(item.targetRows)
                           : (item.schemaApplied ? quesail::trText(QStringLiteral("DDL 已应用")) : QStringLiteral("-"));
            case 7: {
                QString note;
                if (item.status == QLatin1String("pending") && item.elapsedMs == 0)
                    note = quesail::trText(QStringLiteral("等待执行"));
                else if (item.status == QLatin1String("running") && item.elapsedMs == 0)
                    note = quesail::trText(QStringLiteral("正在处理"));
                else
                    note = formatDurationMs(item.elapsedMs);
                if (!item.errorSummary.isEmpty())
                    note += QStringLiteral(" · ") + truncateBounded(item.errorSummary, 160);
                return note;
            }
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole && index.column() == 5) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (item.status == QLatin1String("success") || item.status == QLatin1String("resolved"))
                return QColor(p.success);
            if (item.status == QLatin1String("running"))
                return QColor(p.accent);
            if (item.status == QLatin1String("warning") || item.status == QLatin1String("paused") ||
                item.status == QLatin1String("cancelled") ||
                (item.status == QLatin1String("skipped") && !item.incompatibilityCategory.trimmed().isEmpty()))
                return QColor(p.warning);
            if (item.status == QLatin1String("failed"))
                return QColor(p.danger);
            return QColor(p.textMuted);
        }
        if (role == Qt::ToolTipRole) {
            return truncateBounded(QStringLiteral("[%1] %2.%3 → %4 [%5] · %6")
                                       .arg(quesail::migrationStageLabel(effStage),
                                            item.schema, item.objectName,
                                            item.targetName.isEmpty() ? item.objectName : item.targetName,
                                            resultStatusLabel(item.status), item.errorSummary),
                                   kMaxTooltipChars);
        }
        return {};
    }

bool DataTransferPane::ReportObjectModel::matchesFilter(const quesail::MigrationObjectResult &o) const {
        if (!kindFilter_.isEmpty() && quesail::migrationObjectKindKey(o.kind) != kindFilter_)
            return false;
        if (!statusFilter_.isEmpty() && o.status != statusFilter_)
            return false;
        if (!searchFilter_.isEmpty()) {
            const bool hit = o.objectName.contains(searchFilter_, Qt::CaseInsensitive) ||
                             o.targetName.contains(searchFilter_, Qt::CaseInsensitive) ||
                             o.schema.contains(searchFilter_, Qt::CaseInsensitive) ||
                             o.errorSummary.contains(searchFilter_, Qt::CaseInsensitive);
            if (!hit)
                return false;
        }
        return true;
    }

void DataTransferPane::ReportObjectModel::rebuildFilter() {
        beginResetModel();
        visibleIndices_.clear();
        for (int i = 0; i < objects_.size(); ++i) {
            if (matchesFilter(objects_[i]))
                visibleIndices_.push_back(i);
        }
        endResetModel();
    }

// MigrationTaskListModel

DataTransferPane::MigrationTaskListModel::MigrationTaskListModel(QObject *parent)
    : QAbstractTableModel(parent) {}

void DataTransferPane::MigrationTaskListModel::setTasks(QVector<quesail::MigrationTaskRecord> tasks) {
        allTasks_ = std::move(tasks);
        QSet<QString> validIds;
        validIds.reserve(allTasks_.size());
        for (const auto &t : allTasks_)
            validIds.insert(t.taskId);
        checkedTaskIds_.intersect(validIds);
        rebuildFilter();
    }

QStringList DataTransferPane::MigrationTaskListModel::checkedVisibleTaskIds() const {
        QStringList ids;
        for (int idx : visibleIndices_) {
            const QString &id = allTasks_.at(idx).taskId;
            if (checkedTaskIds_.contains(id))
                ids.append(id);
        }
        return ids;
    }

void DataTransferPane::MigrationTaskListModel::setAllVisibleChecked(bool checked) {
        if (visibleIndices_.isEmpty())
            return;
        for (int idx : visibleIndices_) {
            const QString &id = allTasks_.at(idx).taskId;
            if (checked)
                checkedTaskIds_.insert(id);
            else
                checkedTaskIds_.remove(id);
        }
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }

void DataTransferPane::MigrationTaskListModel::clearChecked() {
        if (checkedTaskIds_.isEmpty())
            return;
        checkedTaskIds_.clear();
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }

Qt::ItemFlags DataTransferPane::MigrationTaskListModel::flags(const QModelIndex &index) const {
        if (!index.isValid())
            return Qt::NoItemFlags;
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            f |= Qt::ItemIsUserCheckable;
        return f;
    }

bool DataTransferPane::MigrationTaskListModel::setData(const QModelIndex &index, const QVariant &value, int role) {
        if (!index.isValid() || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const auto *task = taskAtRow(index.row());
        if (!task)
            return false;
        const bool checked = (static_cast<Qt::CheckState>(value.toInt()) == Qt::Checked);
        if (checked)
            checkedTaskIds_.insert(task->taskId);
        else
            checkedTaskIds_.remove(task->taskId);
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

void DataTransferPane::MigrationTaskListModel::setFilter(const QString &search, const QString &statusKey) {
        search_ = search.trimmed();
        statusKey_ = statusKey.trimmed();
        rebuildFilter();
    }

const quesail::MigrationTaskRecord * DataTransferPane::MigrationTaskListModel::taskAtRow(int row) const {
        if (row < 0 || row >= visibleIndices_.size())
            return nullptr;
        return &allTasks_.at(visibleIndices_.at(row));
    }

int DataTransferPane::MigrationTaskListModel::rowForTaskId(const QString &taskId) const {
        for (int r = 0; r < visibleIndices_.size(); ++r) {
            if (allTasks_.at(visibleIndices_.at(r)).taskId == taskId)
                return r;
        }
        return -1;
    }

int DataTransferPane::MigrationTaskListModel::rowCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : static_cast<int>(visibleIndices_.size());
    }

int DataTransferPane::MigrationTaskListModel::columnCount(const QModelIndex &parent) const {
        return parent.isValid() ? 0 : 6;
    }

QVariant DataTransferPane::MigrationTaskListModel::headerData(int section, Qt::Orientation orientation, int role) const {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("任务名称"));
        case 1: return quesail::trText(QStringLiteral("源库 → 目标库"));
        case 2: return quesail::trText(QStringLiteral("任务状态"));
        case 3: return quesail::trText(QStringLiteral("总体进度"));
        case 4: return quesail::trText(QStringLiteral("对象 / 行数"));
        case 5: return quesail::trText(QStringLiteral("更新时间"));
        default: return {};
        }
    }

QVariant DataTransferPane::MigrationTaskListModel::data(const QModelIndex &index, int role) const {
        if (!index.isValid())
            return {};
        const auto *task = taskAtRow(index.row());
        if (!task)
            return {};

        const auto srcKind = task->sourceDriver != quesail::DatabaseKind::Unknown ? task->sourceDriver
                             : (task->report.sourceDriver != quesail::DatabaseKind::Unknown ? task->report.sourceDriver : task->sourcePortrait.databaseKind);
        const auto dstKind = task->targetDriver != quesail::DatabaseKind::Unknown ? task->targetDriver
                             : (task->report.targetDriver != quesail::DatabaseKind::Unknown ? task->report.targetDriver : task->targetPortrait.databaseKind);
        const QString title = task->title.trimmed().isEmpty() ? task->taskId : task->title.trimmed();
        const QString srcLabel = !task->sourceName.trimmed().isEmpty() ? task->sourceName.trimmed()
                                 : (srcKind != quesail::DatabaseKind::Unknown ? quesail::databaseKindName(srcKind) : QStringLiteral("未指定"));
        const QString dstLabel = !task->targetName.trimmed().isEmpty() ? task->targetName.trimmed()
                                 : (dstKind != quesail::DatabaseKind::Unknown ? quesail::databaseKindName(dstKind) : QStringLiteral("未指定"));
        if (role == Qt::CheckStateRole && index.column() == 0) return checkedTaskIds_.contains(task->taskId) ? Qt::Checked : Qt::Unchecked;
        if (index.column() == 1) {
            using namespace quesail::desktop::data_transfer_detail;
            if (role == kRouteSourceLabelRole) return srcLabel;
            if (role == kRouteTargetLabelRole) return dstLabel;
            if (role == kRouteSourceDriverRole) return static_cast<int>(srcKind);
            if (role == kRouteTargetDriverRole) return static_cast<int>(dstKind);
        }
        if (role == Qt::DisplayRole) { switch (index.column()) {
            case 0: return title;
            case 1: return QStringLiteral("%1 → %2").arg(srcLabel, dstLabel);
            case 2: return quesail::migrationTaskStatusLabel(task->status);
            case 3: {
                const int totalObjs = task->report.objects.size();
                if (totalObjs <= 0)
                    return QStringLiteral("0%");
                int done = 0;
                int failed = 0;
                for (const auto &o : task->report.objects) {
                    if (o.status == QLatin1String("success") || o.status == QLatin1String("skipped") ||
                        o.status == QLatin1String("warning")) {
                        ++done;
                    } else if (o.status == QLatin1String("failed") || o.status == QLatin1String("error")) {
                        ++failed;
                    }
                }
                const int pct = qBound(0, static_cast<int>((done * 100LL) / totalObjs), 100);
                if (failed > 0)
                    return quesail::trText(QStringLiteral("%1% (%2/%3 · %4 失败)")).arg(pct).arg(done).arg(totalObjs).arg(failed);
                return QStringLiteral("%1% (%2/%3)").arg(pct).arg(done).arg(totalObjs);
            }
            case 4: {
                if (task->report.objects.isEmpty() && !task->sourcePortrait.objectCounts.isEmpty()) {
                    int assessedObjs = 0;
                    for (const int cnt : task->sourcePortrait.objectCounts)
                        assessedObjs += cnt;
                    if (assessedObjs > 0) {
                        return quesail::trText(QStringLiteral("已评估 %1 对象 · 0 行")).arg(assessedObjs);
                    }
                }
                return quesail::trText(QStringLiteral("%1 个对象 · %2 行"))
                    .arg(task->report.objects.size())
                    .arg(task->report.totalMigratedRows);
            }
            case 5: {
                const QString ts = task->updatedAt.isEmpty() ? task->createdAt : task->updatedAt;
                if (ts.isEmpty())
                    return QStringLiteral("-");
                const QDateTime dt = QDateTime::fromString(ts, Qt::ISODate);
                return dt.isValid() ? dt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : ts;
            }
            default:
                return {};
            }
        }
        if (role == Qt::ForegroundRole && index.column() == 2) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            switch (task->status) {
            case quesail::MigrationTaskStatus::Completed:
            case quesail::MigrationTaskStatus::Confirmed:
                return QColor(p.success);
            case quesail::MigrationTaskStatus::CompletedWithErrors:
                return QColor(p.warning);
            case quesail::MigrationTaskStatus::Paused:
            case quesail::MigrationTaskStatus::Running:
            case quesail::MigrationTaskStatus::Profiling:
            case quesail::MigrationTaskStatus::PreChecking:
                return QColor(p.accent);
            case quesail::MigrationTaskStatus::Archived:
                return QColor(p.textMuted);
            case quesail::MigrationTaskStatus::Pending:
                return {};
            }
        }
        if (role == Qt::ToolTipRole) {
            return quesail::trText(QStringLiteral("任务名称：%1\n任务 ID：%2\n流向：%3 → %4\n状态：%5"))
                .arg(title, task->taskId, srcLabel, dstLabel,
                     quesail::migrationTaskStatusLabel(task->status));
        }
        return {};
    }

void DataTransferPane::MigrationTaskListModel::rebuildFilter() {
        beginResetModel();
        visibleIndices_.clear();
        for (int i = 0; i < allTasks_.size(); ++i) {
            const auto &t = allTasks_.at(i);
            if (!statusKey_.isEmpty() && quesail::migrationTaskStatusKey(t.status) != statusKey_)
                continue;
            if (!search_.isEmpty()) {
                const bool hit = t.title.contains(search_, Qt::CaseInsensitive) ||
                                 t.taskId.contains(search_, Qt::CaseInsensitive) ||
                                 t.sourceName.contains(search_, Qt::CaseInsensitive) ||
                                 t.targetName.contains(search_, Qt::CaseInsensitive);
                if (!hit)
                    continue;
            }
            visibleIndices_.push_back(i);
        }
        endResetModel();
    }

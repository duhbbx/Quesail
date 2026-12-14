#include "data_transfer_pane.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "migration_copilot_panel.hpp"
#include "migration_report_dashboard.hpp"
#include "migration_report_pdf.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/local_store.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/table_design.hpp"

namespace {

QString defaultAiRisksPrompt() {
    return QStringLiteral("点击「获取 AI 建议」可对存储过程、函数、触发器或复杂视图生成方言改写与风险提示");
}

} // namespace

#include <QAbstractTableModel>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QWaitCondition>
#include <QWidgetAction>

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

namespace {

constexpr int kMaxTooltipChars = 1024;
constexpr int kMaxDisplayChars = 512;
constexpr int kMaxDdlPreviewChars = 256 * 1024;
constexpr int kMaxLogLines = 2000;
constexpr int kMaxPortraitRows = 1000;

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
        return QStringLiteral("columns");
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
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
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
                                                      quesail::MigrationObjectPlan **parentOut = nullptr) {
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
                                                          const quesail::MigrationObjectPlan **parentOut = nullptr) {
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

} // namespace

// ============================================================================
// 1. PortraitDetailModel
// ============================================================================
class DataTransferPane::PortraitDetailModel final : public QAbstractTableModel {
public:
    struct Row {
        QString category;
        QString schema;
        QString objectName;
        QString kindLabel;
        QString iconKey;
        QString metric;
        QString detail;
        QString severity; // "normal" / "warning" / "danger" / "accent"
    };

    explicit PortraitDetailModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setPortrait(const quesail::SourceDatabasePortrait &portrait, const QString &filterKey) {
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

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : rows_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 6;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

private:
    QVector<Row> rows_;
};

// ============================================================================
// 2. PreCheckModel
// ============================================================================
class DataTransferPane::PreCheckModel final : public QAbstractTableModel {
public:
    explicit PreCheckModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setItems(QVector<quesail::PreCheckItem> *items) {
        beginResetModel();
        items_ = items;
        endResetModel();
    }

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    quesail::PreCheckItem *itemAt(int row) {
        if (!items_ || row < 0 || row >= items_->size())
            return nullptr;
        return &(*items_)[row];
    }

    const quesail::PreCheckItem *itemAt(int row) const {
        if (!items_ || row < 0 || row >= items_->size())
            return nullptr;
        return &(*items_)[row];
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !items_) ? 0 : items_->size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

private:
    QVector<quesail::PreCheckItem> *items_ = nullptr;
};

// ============================================================================
// 3. ObjectPlanModel
// ============================================================================
class DataTransferPane::ObjectPlanModel final : public QAbstractTableModel {
public:
    struct RowEntry {
        int planIndex = -1;
        int subIndex = -1;    // >= 0 for Stage 4 sub-objects
        bool isDataRow = false; // true for Stage 3 TableData
        int stageOrder = 2;
    };

    explicit ObjectPlanModel(bool compactPreview = false, QObject *parent = nullptr)
        : QAbstractTableModel(parent), compactPreview_(compactPreview) {}

    void setPlan(quesail::MigrationTaskPlan *plan) {
        plan_ = plan;
        rebuildFilter();
    }

    void setFilters(const QString &kindKey, const QString &schemaFilter, const QString &searchText,
                    bool onlySelected = false, const QString &previewCategory = {}, int stageFilter = 0) {
        kindFilter_ = kindKey.trimmed();
        schemaFilter_ = schemaFilter.trimmed();
        searchFilter_ = searchText.trimmed();
        onlySelected_ = onlySelected;
        previewCategory_ = previewCategory.trimmed();
        stageFilter_ = stageFilter;
        rebuildFilter();
    }

    void setAllVisibleChecked(bool checked) {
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

    void refreshObjectByKey(const QString &objectKey) {
        const int row = visibleRowForKey(objectKey);
        if (row >= 0)
            emit dataChanged(index(row, 0), index(row, columnCount() - 1));
    }

    QString entryKey(const RowEntry &entry) const {
        if (!plan_ || entry.planIndex < 0 || entry.planIndex >= plan_->objects.size())
            return {};
        const auto &obj = plan_->objects[entry.planIndex];
        if (entry.isDataRow)
            return makeTableDataObjectKey(obj.schema, obj.name);
        if (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size())
            return obj.subObjects[entry.subIndex].objectKey;
        return obj.objectKey;
    }

    QString entryKeyAtVisibleRow(int row) const {
        if (row < 0 || row >= visibleEntries_.size())
            return {};
        return entryKey(visibleEntries_[row]);
    }

    int visibleRowForKey(const QString &objectKey) const {
        if (!plan_ || objectKey.isEmpty())
            return -1;
        for (int row = 0; row < visibleEntries_.size(); ++row) {
            if (entryKey(visibleEntries_[row]) == objectKey)
                return row;
        }
        return -1;
    }

    bool isDataRowAtVisibleRow(int row) const {
        return row >= 0 && row < visibleEntries_.size() && visibleEntries_[row].isDataRow;
    }

    quesail::TableSubObjectPlan *subObjectAtVisibleRow(int row) {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const auto &entry = visibleEntries_[row];
        if (entry.subIndex < 0 || entry.planIndex < 0 || entry.planIndex >= plan_->objects.size())
            return nullptr;
        auto &subs = plan_->objects[entry.planIndex].subObjects;
        return (entry.subIndex < subs.size()) ? &subs[entry.subIndex] : nullptr;
    }

    const quesail::TableSubObjectPlan *subObjectAtVisibleRow(int row) const {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const auto &entry = visibleEntries_[row];
        if (entry.subIndex < 0 || entry.planIndex < 0 || entry.planIndex >= plan_->objects.size())
            return nullptr;
        const auto &subs = plan_->objects[entry.planIndex].subObjects;
        return (entry.subIndex < subs.size()) ? &subs[entry.subIndex] : nullptr;
    }

    quesail::MigrationObjectPlan *objectAtVisibleRow(int row) {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const int idx = visibleEntries_[row].planIndex;
        if (idx < 0 || idx >= plan_->objects.size())
            return nullptr;
        return &plan_->objects[idx];
    }

    const quesail::MigrationObjectPlan *objectAtVisibleRow(int row) const {
        if (!plan_ || row < 0 || row >= visibleEntries_.size())
            return nullptr;
        const int idx = visibleEntries_[row].planIndex;
        if (idx < 0 || idx >= plan_->objects.size())
            return nullptr;
        return &plan_->objects[idx];
    }

    int totalFlattenedCount() const {
        return allEntriesCount_;
    }

    int selectedCount() const {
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

    qint64 selectedBytes() const {
        if (!plan_)
            return 0;
        qint64 bytes = 0;
        for (const auto &obj : plan_->objects) {
            if (obj.selected && (obj.kind != quesail::MigrationObjectKind::Table || obj.migrateData))
                bytes += qMax<qint64>(0, obj.sizeBytes);
        }
        return bytes;
    }

    qint64 selectedRows() const {
        if (!plan_)
            return 0;
        qint64 rows = 0;
        for (const auto &obj : plan_->objects) {
            if (obj.selected && (obj.kind != quesail::MigrationObjectKind::Table || obj.migrateData))
                rows += qMax<qint64>(0, obj.rowCount);
        }
        return rows;
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : visibleEntries_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        if (parent.isValid())
            return 0;
        return compactPreview_ ? 3 : 8;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    Qt::ItemFlags flags(const QModelIndex &index) const override {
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

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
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

private:
    void rebuildFilter() {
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

            for (const RowEntry &entry : allRows) {
                const auto &obj = plan_->objects[entry.planIndex];
                const auto *sub = (entry.subIndex >= 0 && entry.subIndex < obj.subObjects.size())
                                      ? &obj.subObjects[entry.subIndex]
                                      : nullptr;
                const bool effSelected = entry.isDataRow
                                             ? (obj.selected && obj.migrateData)
                                             : (sub ? (obj.selected && sub->selected) : obj.selected);
                const quesail::MigrationObjectKind effKind =
                    entry.isDataRow ? quesail::MigrationObjectKind::TableData
                                    : (sub ? sub->kind : obj.kind);
                const quesail::DdlConversionStatus convStatus =
                    sub ? sub->conversionStatus
                        : (entry.isDataRow ? quesail::DdlConversionStatus::AutoSuccess : obj.conversionStatus);
                const QString effName = entry.isDataRow
                                            ? quesail::trText(QStringLiteral("%1 [数据]")).arg(obj.name)
                                            : (sub ? (obj.name + QLatin1Char('.') + sub->name) : obj.name);
                const QString effTgt = sub ? sub->targetName : obj.targetName;

                if (onlySelected_ && !effSelected)
                    continue;
                if (stageFilter_ > 0 && entry.stageOrder != stageFilter_)
                    continue;
                if (!schemaFilter_.isEmpty() && obj.schema.compare(schemaFilter_, Qt::CaseInsensitive) != 0)
                    continue;
                if (!kindFilter_.isEmpty() && quesail::migrationObjectKindKey(effKind) != kindFilter_)
                    continue;
                if (!previewCategory_.isEmpty()) {
                    if (previewCategory_.startsWith(QLatin1String("stage"))) {
                        const int wantStage = previewCategory_.mid(5).toInt();
                        if (wantStage > 0 && entry.stageOrder != wantStage)
                            continue;
                    } else if (previewCategory_ == QLatin1String("attention")) {
                        if (convStatus != quesail::DdlConversionStatus::Warning &&
                            convStatus != quesail::DdlConversionStatus::Degradable &&
                            convStatus != quesail::DdlConversionStatus::Skippable &&
                            convStatus != quesail::DdlConversionStatus::ManualRequired)
                            continue;
                    }
                }
                if (!searchFilter_.isEmpty()) {
                    const bool hit = effName.contains(searchFilter_, Qt::CaseInsensitive) ||
                                     effTgt.contains(searchFilter_, Qt::CaseInsensitive) ||
                                     obj.schema.contains(searchFilter_, Qt::CaseInsensitive);
                    if (!hit)
                        continue;
                }
                visibleEntries_.push_back(entry);
            }
        }
        endResetModel();
    }

    bool compactPreview_ = false;
    quesail::MigrationTaskPlan *plan_ = nullptr;
    QString kindFilter_;
    QString schemaFilter_;
    QString searchFilter_;
    QString previewCategory_;
    int stageFilter_ = 0;
    bool onlySelected_ = false;
    int allEntriesCount_ = 0;
    QVector<RowEntry> visibleEntries_;
};

// ============================================================================
// 4. ColumnMappingModel
// ============================================================================
class DataTransferPane::ColumnMappingModel final : public QAbstractTableModel {
public:
    explicit ColumnMappingModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setObjectPlan(quesail::MigrationObjectPlan *obj, const quesail::ConnectionProfile *targetProfile) {
        beginResetModel();
        obj_ = obj;
        targetProfile_ = targetProfile;
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        if (parent.isValid() || !obj_)
            return 0;
        return obj_->tablePlan.columnMappings.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 6;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if ((index.column() == 1 || index.column() == 3) && obj_)
            base |= Qt::ItemIsEditable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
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

private:
    void regenerateTargetDdl() {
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

    quesail::MigrationObjectPlan *obj_ = nullptr;
    const quesail::ConnectionProfile *targetProfile_ = nullptr;
};

// ============================================================================
// 5. AiChangesModel
// ============================================================================
class DataTransferPane::AiChangesModel final : public QAbstractTableModel {
public:
    explicit AiChangesModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setChanges(QVector<quesail::AiConversionChange> *changes) {
        beginResetModel();
        changes_ = changes;
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return (parent.isValid() || !changes_) ? 0 : changes_->size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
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

private:
    QVector<quesail::AiConversionChange> *changes_ = nullptr;
};

// ============================================================================
// 6. ErrorQueueModel
// ============================================================================
class DataTransferPane::ErrorQueueModel final : public QAbstractTableModel {
public:
    explicit ErrorQueueModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setErrors(QVector<quesail::MigrationErrorRecord> *errors) {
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

    void setFilters(int categoryValue, const QString &kindKey, const QString &searchText) {
        categoryFilter_ = categoryValue;
        kindFilter_ = kindKey.trimmed();
        searchFilter_ = searchText.trimmed();
        rebuildFilter();
    }

    void refresh() {
        rebuildFilter();
    }

    quesail::MigrationErrorRecord *errorAtVisibleRow(int row) {
        if (!errors_ || row < 0 || row >= visibleIndices_.size())
            return nullptr;
        const int idx = visibleIndices_[row];
        return (idx >= 0 && idx < errors_->size()) ? &(*errors_)[idx] : nullptr;
    }

    const quesail::MigrationErrorRecord *errorAtVisibleRow(int row) const {
        if (!errors_ || row < 0 || row >= visibleIndices_.size())
            return nullptr;
        const int idx = visibleIndices_[row];
        return (idx >= 0 && idx < errors_->size()) ? &(*errors_)[idx] : nullptr;
    }

    int visibleRowForObject(const QString &schema, const QString &name) const {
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

    QSet<QString> checkedObjectKeys() const {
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

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : visibleIndices_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 7;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            base |= Qt::ItemIsUserCheckable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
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

private:
    void rebuildFilter() {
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

    QVector<quesail::MigrationErrorRecord> *errors_ = nullptr;
    QSet<QString> checkedKeys_;
    int categoryFilter_ = -1;
    QString kindFilter_;
    QString searchFilter_;
    QVector<int> visibleIndices_;
};

// ============================================================================
// 7. VerificationTableModel
// ============================================================================
class DataTransferPane::VerificationTableModel final : public QAbstractTableModel {
public:
    enum class Mode { ObjectCounts, RowCounts, Routines, SampledDiffs, ForeignKeys };

    explicit VerificationTableModel(Mode mode, QObject *parent = nullptr)
        : QAbstractTableModel(parent), mode_(mode) {}

    void setDataFromVerification(const quesail::PostMigrationVerification &ver) {
        beginResetModel();
        objectCounts_ = ver.objectCounts;
        rowCounts_ = ver.rowCounts;
        routines_ = ver.routineChecks;
        samples_ = ver.sampledDiffs;
        foreignKeys_ = ver.foreignKeyChecks;
        endResetModel();
    }

    void clear() {
        beginResetModel();
        objectCounts_.clear();
        rowCounts_.clear();
        routines_.clear();
        samples_.clear();
        foreignKeys_.clear();
        endResetModel();
    }

    QPair<QString, QString> schemaAndNameAt(int row) const {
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

    const quesail::SampledDataDiff *sampleDiffAtRow(int row) const {
        if (mode_ != Mode::SampledDiffs || row < 0 || row >= samples_.size())
            return nullptr;
        return &samples_[row];
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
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

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

private:
    Mode mode_;
    QVector<quesail::ObjectCountCheck> objectCounts_;
    QVector<quesail::TableRowCountCheck> rowCounts_;
    QVector<quesail::RoutineCompileCheck> routines_;
    QVector<quesail::SampledDataDiff> samples_;
    QVector<quesail::ForeignKeyIntegrityCheck> foreignKeys_;
};

// ============================================================================
// 8. ReportObjectModel
// ============================================================================
class DataTransferPane::ReportObjectModel final : public QAbstractTableModel {
public:
    explicit ReportObjectModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setObjects(QVector<quesail::MigrationObjectResult> objects) {
        objects_ = std::move(objects);
        indexByKey_.clear();
        indexByKey_.reserve(objects_.size());
        for (int i = 0; i < objects_.size(); ++i) {
            if (!objects_[i].objectKey.isEmpty())
                indexByKey_.insert(objects_[i].objectKey, i);
        }
        rebuildFilter();
    }

    void setAllObjects(QVector<quesail::MigrationObjectResult> objects) {
        setObjects(std::move(objects));
    }

    void upsertObject(const quesail::MigrationObjectResult &item) {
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

    const quesail::MigrationObjectResult *objectAtVisibleRow(int row) const {
        if (row < 0 || row >= visibleIndices_.size())
            return nullptr;
        const int idx = visibleIndices_[row];
        return (idx >= 0 && idx < objects_.size()) ? &objects_[idx] : nullptr;
    }

    int totalCount() const {
        return objects_.size();
    }

    int completedCount() const {
        int done = 0;
        for (const auto &o : objects_) {
            if (o.status != QLatin1String("pending") && o.status != QLatin1String("running"))
                ++done;
        }
        return done;
    }

    void setFilters(const QString &kindKey, const QString &statusFilter, const QString &searchText) {
        kindFilter_ = kindKey.trimmed();
        statusFilter_ = statusFilter.trimmed();
        searchFilter_ = searchText.trimmed();
        rebuildFilter();
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : visibleIndices_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 8;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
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

private:
    bool matchesFilter(const quesail::MigrationObjectResult &o) const {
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

    void rebuildFilter() {
        beginResetModel();
        visibleIndices_.clear();
        for (int i = 0; i < objects_.size(); ++i) {
            if (matchesFilter(objects_[i]))
                visibleIndices_.push_back(i);
        }
        endResetModel();
    }

    QVector<quesail::MigrationObjectResult> objects_;
    QHash<QString, int> indexByKey_;
    QString kindFilter_;
    QString statusFilter_;
    QString searchFilter_;
    QVector<int> visibleIndices_;
};

class DataTransferPane::MigrationTaskListModel final : public QAbstractTableModel {
public:
    explicit MigrationTaskListModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setTasks(QVector<quesail::MigrationTaskRecord> tasks) {
        allTasks_ = std::move(tasks);
        QSet<QString> validIds;
        validIds.reserve(allTasks_.size());
        for (const auto &t : allTasks_)
            validIds.insert(t.taskId);
        checkedTaskIds_.intersect(validIds);
        rebuildFilter();
    }

    QStringList checkedVisibleTaskIds() const {
        QStringList ids;
        for (int idx : visibleIndices_) {
            const QString &id = allTasks_.at(idx).taskId;
            if (checkedTaskIds_.contains(id))
                ids.append(id);
        }
        return ids;
    }

    void setAllVisibleChecked(bool checked) {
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

    void clearChecked() {
        if (checkedTaskIds_.isEmpty())
            return;
        checkedTaskIds_.clear();
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            f |= Qt::ItemIsUserCheckable;
        return f;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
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

    void setFilter(const QString &search, const QString &statusKey) {
        search_ = search.trimmed();
        statusKey_ = statusKey.trimmed();
        rebuildFilter();
    }

    const quesail::MigrationTaskRecord *taskAtRow(int row) const {
        if (row < 0 || row >= visibleIndices_.size())
            return nullptr;
        return &allTasks_.at(visibleIndices_.at(row));
    }

    int rowForTaskId(const QString &taskId) const {
        for (int r = 0; r < visibleIndices_.size(); ++r) {
            if (allTasks_.at(visibleIndices_.at(r)).taskId == taskId)
                return r;
        }
        return -1;
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : static_cast<int>(visibleIndices_.size());
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 6;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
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

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid())
            return {};
        const auto *task = taskAtRow(index.row());
        if (!task)
            return {};

        const QString title = task->title.trimmed().isEmpty() ? task->taskId : task->title.trimmed();
        const QString srcLabel = !task->sourceName.trimmed().isEmpty()
                                     ? task->sourceName.trimmed()
                                     : (task->sourceDriver != quesail::DatabaseKind::Unknown
                                            ? quesail::databaseKindName(task->sourceDriver)
                                            : QStringLiteral("未指定"));
        const QString dstLabel = !task->targetName.trimmed().isEmpty()
                                     ? task->targetName.trimmed()
                                     : (task->targetDriver != quesail::DatabaseKind::Unknown
                                            ? quesail::databaseKindName(task->targetDriver)
                                            : QStringLiteral("未指定"));

        if (role == Qt::CheckStateRole && index.column() == 0)
            return checkedTaskIds_.contains(task->taskId) ? Qt::Checked : Qt::Unchecked;

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0:
                return title;
            case 1:
                return QStringLiteral("%1 → %2").arg(srcLabel, dstLabel);
            case 2:
                return quesail::migrationTaskStatusLabel(task->status);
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

private:
    void rebuildFilter() {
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

    QVector<quesail::MigrationTaskRecord> allTasks_;
    QString search_;
    QString statusKey_;
    QVector<int> visibleIndices_;
    QSet<QString> checkedTaskIds_;
};

// ============================================================================
// DataTransferPane Constructor / Destructor / Public API
// ============================================================================
DataTransferPane::DataTransferPane(
    const QVector<quesail::ConnectionProfile> *profiles,
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
    QString dataDirectory,
    QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      authenticate_(std::move(authenticate)),
      dataDirectory_(std::move(dataDirectory)) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("dataTransferPane"));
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
    stopOperation();
    if (activeAiCompletion_) {
        activeAiCompletion_->cancel();
    }
    if (activeThread_) {
        activeThread_->disconnect(this);
        activeThread_->wait();
    }
    if (webhookThread_) {
        webhookThread_->disconnect(this);
    }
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
void DataTransferPane::setupUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    rootStack_ = new QStackedWidget(this);
    rootStack_->setObjectName(QStringLiteral("transferRootStack"));
    outer->addWidget(rootStack_, 1);

    buildTaskListView();
    buildTaskDetailView();

    // Opening Migration from toolbar/menu enters the Task List view first.
    rootStack_->setCurrentWidget(taskListPage_);
}

void DataTransferPane::buildTaskListView() {
    taskListPage_ = new QWidget(rootStack_);
    taskListPage_->setObjectName(QStringLiteral("transferTaskListPage"));
    auto *layout = new QVBoxLayout(taskListPage_);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(8);

    // Header + Actions Card
    auto *headerCard = new QFrame(taskListPage_);
    quesail::ui::styleCardPanel(headerCard);
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(12, 8, 12, 8);
    headerLayout->setSpacing(8);

    auto *titleLbl = new QLabel(QStringLiteral("数据库迁移任务列表"), headerCard);
    titleLbl->setStyleSheet(QStringLiteral("font-weight:600; font-size:14px;"));

    taskListSearchInput_ = new quesail::ui::TextInput(headerCard);
    taskListSearchInput_->setObjectName(QStringLiteral("transferTaskListSearch"));
    taskListSearchInput_->setPlaceholderText(QStringLiteral("按任务名称或连接名搜索"));
    taskListSearchInput_->setClearButtonEnabled(true);
    taskListSearchInput_->setMinimumWidth(200);

    taskListStatusFilter_ = new quesail::ui::Select(headerCard);
    taskListStatusFilter_->setObjectName(QStringLiteral("transferTaskListStatusFilter"));
    taskListStatusFilter_->addItem(QStringLiteral("全部状态"), QStringLiteral(""));
    for (auto st : {quesail::MigrationTaskStatus::Pending,
                    quesail::MigrationTaskStatus::Profiling,
                    quesail::MigrationTaskStatus::PreChecking,
                    quesail::MigrationTaskStatus::Running,
                    quesail::MigrationTaskStatus::Paused,
                    quesail::MigrationTaskStatus::Completed,
                    quesail::MigrationTaskStatus::CompletedWithErrors,
                    quesail::MigrationTaskStatus::Confirmed,
                    quesail::MigrationTaskStatus::Archived}) {
        taskListStatusFilter_->addItem(quesail::migrationTaskStatusLabel(st),
                                       quesail::migrationTaskStatusKey(st));
    }

    createTaskListButton_ = new quesail::ui::PushButton(QStringLiteral("新建任务"), headerCard);
    createTaskListButton_->setObjectName(QStringLiteral("transferTaskListCreateBtn"));
    createTaskListButton_->setProperty("primary", true);

    openTaskListButton_ = new quesail::ui::Button(QStringLiteral("任务详情"),
                                                  QStringLiteral("transferTaskListOpenBtn"),
                                                  quesail::ui::QuickActionIcon::Outline,
                                                  headerCard);
    editTaskListButton_ = new quesail::ui::Button(QStringLiteral("修改任务"),
                                                  QStringLiteral("transferTaskListEditBtn"),
                                                  quesail::ui::QuickActionIcon::Edit,
                                                  headerCard);
    deleteTaskListButton_ = new quesail::ui::Button(QStringLiteral("删除任务"),
                                                    QStringLiteral("transferTaskListDeleteBtn"),
                                                    quesail::ui::QuickActionIcon::Remove,
                                                    headerCard);
    selectAllTasksButton_ = new quesail::ui::Button(QStringLiteral("全选"),
                                                    QStringLiteral("transferTaskListSelectAllBtn"),
                                                    quesail::ui::QuickActionIcon::SelectAll,
                                                    headerCard);
    clearTaskSelectionButton_ = new quesail::ui::Button(QStringLiteral("取消全选"),
                                                        QStringLiteral("transferTaskListClearSelBtn"),
                                                        quesail::ui::QuickActionIcon::Close,
                                                        headerCard);
    refreshTaskListButton_ = new quesail::ui::Button(QStringLiteral("刷新"),
                                                     QStringLiteral("transferTaskListRefreshBtn"),
                                                     quesail::ui::QuickActionIcon::Refresh,
                                                     headerCard);

    headerLayout->addWidget(titleLbl);
    headerLayout->addSpacing(8);
    headerLayout->addWidget(taskListSearchInput_, 1);
    headerLayout->addWidget(taskListStatusFilter_);
    headerLayout->addWidget(refreshTaskListButton_);
    headerLayout->addWidget(selectAllTasksButton_);
    headerLayout->addWidget(clearTaskSelectionButton_);
    headerLayout->addWidget(deleteTaskListButton_);
    headerLayout->addWidget(editTaskListButton_);
    headerLayout->addWidget(openTaskListButton_);
    headerLayout->addWidget(createTaskListButton_);
    layout->addWidget(headerCard);

    // Task Table Card
    auto *tableCard = new QFrame(taskListPage_);
    quesail::ui::styleCardPanel(tableCard);
    auto *tableLayout = new QVBoxLayout(tableCard);
    tableLayout->setContentsMargins(8, 8, 8, 8);
    tableLayout->setSpacing(6);

    taskListModel_ = new MigrationTaskListModel(this);
    taskListTableView_ = new QTableView(tableCard);
    taskListTableView_->setObjectName(QStringLiteral("transferTaskListTable"));
    taskListTableView_->setModel(taskListModel_);
    taskListTableView_->setAlternatingRowColors(true);
    taskListTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    taskListTableView_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    taskListTableView_->verticalHeader()->setVisible(false);
    taskListTableView_->horizontalHeader()->setStretchLastSection(true);
    taskListTableView_->setColumnWidth(0, 220);
    taskListTableView_->setColumnWidth(1, 240);
    taskListTableView_->setColumnWidth(2, 110);
    taskListTableView_->setColumnWidth(3, 120);
    taskListTableView_->setColumnWidth(4, 150);
    taskListTableView_->setContextMenuPolicy(Qt::CustomContextMenu);

    auto *hintLbl = new QLabel(
        QStringLiteral("提示：任务名称不可重复。支持勾选左侧复选框或按住 Command / Shift 多选后批量删除；双击任务可进入详情。"),
        tableCard);
    hintLbl->setObjectName(QStringLiteral("muted"));

    tableLayout->addWidget(taskListTableView_, 1);
    tableLayout->addWidget(hintLbl);
    layout->addWidget(tableCard, 1);

    rootStack_->addWidget(taskListPage_);

    connect(createTaskListButton_, &QPushButton::clicked, this, &DataTransferPane::promptCreateTaskDialog);
    connect(openTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::openSelectedTaskFromList);
    connect(editTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::promptEditSelectedTaskDialog);
    connect(selectAllTasksButton_, &QToolButton::clicked, this, [this] { setAllVisibleTasksChecked(true); });
    connect(clearTaskSelectionButton_, &QToolButton::clicked, this, [this] { setAllVisibleTasksChecked(false); });
    connect(deleteTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::deleteSelectedTaskFromList);
    connect(refreshTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::refreshTaskListTable);
    connect(taskListSearchInput_, &QLineEdit::textChanged, this, [this] {
        taskListModel_->setFilter(taskListSearchInput_->text(),
                                  taskListStatusFilter_->currentData().toString());
        updateActionStates();
    });
    connect(taskListStatusFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        taskListModel_->setFilter(taskListSearchInput_->text(),
                                  taskListStatusFilter_->currentData().toString());
        updateActionStates();
    });
    connect(taskListModel_, &QAbstractItemModel::dataChanged,
            this, [this](const QModelIndex &, const QModelIndex &) {
        updateActionStates();
    });
    connect(taskListTableView_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, [this](const QItemSelection &, const QItemSelection &) {
        updateActionStates();
    });
    connect(taskListTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) {
        updateActionStates();
    });
    connect(taskListTableView_, &QTableView::doubleClicked, this, [this](const QModelIndex &) {
        openSelectedTaskFromList();
    });
    connect(taskListTableView_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const auto idx = taskListTableView_->indexAt(pos);
        if (!idx.isValid())
            return;
        if (!taskListTableView_->selectionModel()->isRowSelected(idx.row(), QModelIndex()))
            taskListTableView_->selectRow(idx.row());
        const QStringList selIds = selectedListTaskIds();
        QMenu menu(this);
        auto *openAct = menu.addAction(QStringLiteral("打开任务详情"));
        auto *editAct = menu.addAction(QStringLiteral("修改任务"));
        auto *delAct = menu.addAction(
            selIds.size() > 1 ? quesail::trText(QStringLiteral("删除所选任务 (%1)")).arg(selIds.size())
                              : QStringLiteral("删除任务"));
        QAction *chosen = menu.exec(taskListTableView_->viewport()->mapToGlobal(pos));
        if (chosen == openAct)
            openSelectedTaskFromList();
        else if (chosen == editAct)
            promptEditSelectedTaskDialog();
        else if (chosen == delAct)
            deleteSelectedTaskFromList();
    });
}

void DataTransferPane::buildTaskDetailView() {
    taskDetailPage_ = new QWidget(rootStack_);
    taskDetailPage_->setObjectName(QStringLiteral("transferTaskDetailPage"));
    auto *root = new QVBoxLayout(taskDetailPage_);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    buildTopTaskBar(root);
    buildStepperBar(root);

    detailContentSplitter_ = new QSplitter(Qt::Horizontal, taskDetailPage_);
    detailContentSplitter_->setObjectName(QStringLiteral("transferDetailContentSplitter"));
    detailContentSplitter_->setChildrenCollapsible(false);

    pageStack_ = new QStackedWidget(detailContentSplitter_);
    pageStack_->setObjectName(QStringLiteral("transferPageStack"));
    detailContentSplitter_->addWidget(pageStack_);

    copilotPanel_ = new MigrationCopilotPanel(detailContentSplitter_);
    detailContentSplitter_->addWidget(copilotPanel_);
    detailContentSplitter_->setStretchFactor(0, 3);
    detailContentSplitter_->setStretchFactor(1, 1);
    detailContentSplitter_->setSizes({920, 330});

    root->addWidget(detailContentSplitter_, 1);

    buildPageConnectAssess();
    buildPageObjectsPolicy();
    buildPageSqlPreviewAi();
    buildPageExecutionMonitor();
    buildPageResultPending();

    rootStack_->addWidget(taskDetailPage_);

    connect(copilotPanel_, &MigrationCopilotPanel::autonomyModeChanged, this, [this](quesail::MigrationAiAutonomyMode mode) {
        currentMemory_.autonomyMode = mode;
        saveCurrentTaskMemory();
        updateActionStates();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::maxAutoRetryRoundsChanged, this, [this](int rounds) {
        currentMemory_.maxAutoRetryRounds = qBound(1, rounds, 3);
        saveCurrentTaskMemory();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::allowSampleInspectChanged, this, [this](bool allowed) {
        currentMemory_.allowSampleInspect = allowed;
        saveCurrentTaskMemory();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::memoryEdited, this, [this](const quesail::MigrationTaskMemory &updated) {
        currentMemory_ = updated;
        saveCurrentTaskMemory();
        syncCopilotSummary();
    });
    connect(copilotPanel_, &MigrationCopilotPanel::knowledgeBaseEdited, this, [this](const quesail::MigrationDialectKnowledgeBase &updatedKb) {
        knowledgeBase_ = updatedKb;
        quesail::saveMigrationKnowledgeBase(workspaceDataDirectory(), knowledgeBase_);
        const auto srcDriver = currentTask_.sourceDriver != quesail::DatabaseKind::Unknown
                                   ? currentTask_.sourceDriver
                                   : currentMemory_.l1Facts.sourceDriver;
        const auto dstDriver = currentTask_.targetDriver != quesail::DatabaseKind::Unknown
                                   ? currentTask_.targetDriver
                                   : currentMemory_.l1Facts.targetDriver;
        if (!currentMemory_.archivedReadOnly &&
            srcDriver != quesail::DatabaseKind::Unknown &&
            dstDriver != quesail::DatabaseKind::Unknown) {
            if (quesail::mountKnowledgeBaseRulesIntoTaskMemory(currentMemory_, knowledgeBase_, srcDriver, dstDriver) > 0)
                saveCurrentTaskMemory();
        }
    });
    quesail::loadMigrationKnowledgeBase(workspaceDataDirectory(), knowledgeBase_);
    copilotPanel_->setKnowledgeBase(knowledgeBase_);
    connect(copilotPanel_, &MigrationCopilotPanel::questionSubmitted, this, &DataTransferPane::askCopilotQuestionAsync);
    connect(copilotPanel_, &MigrationCopilotPanel::batchAutoHealRequested, this, [this] {
        runAiBatchAutoHealAsync(false);
    });
    connect(copilotPanel_, &MigrationCopilotPanel::closeRequested, this, [this] {
        if (copilotPanel_)
            copilotPanel_->hide();
        if (toggleCopilotButton_) {
            QSignalBlocker b(toggleCopilotButton_);
            toggleCopilotButton_->setChecked(false);
        }
    });

    setCurrentPageIndex(PageConnectAssess);
}

void DataTransferPane::buildTopTaskBar(QVBoxLayout *root) {
    topTaskCard_ = new QFrame(taskDetailPage_);
    topTaskCard_->setObjectName(QStringLiteral("transferTopTaskCard"));
    quesail::ui::styleCardPanel(topTaskCard_);
    auto *row = new QHBoxLayout(topTaskCard_);
    row->setContentsMargins(10, 6, 10, 6);
    row->setSpacing(8);

    backToTaskListButton_ = new quesail::ui::Button(QStringLiteral("返回任务列表"),
                                                    QStringLiteral("transferBackToTaskListBtn"),
                                                    quesail::ui::QuickActionIcon::Previous,
                                                    topTaskCard_);

    taskTitleLabel_ = new QLabel(QStringLiteral("未命名任务"), topTaskCard_);
    taskTitleLabel_->setObjectName(QStringLiteral("transferTaskTitleLabel"));
    taskTitleLabel_->setStyleSheet(QStringLiteral("font-weight:600; font-size:13px;"));

    renameTaskButton_ = new quesail::ui::Button(QStringLiteral("修改名称"),
                                                QStringLiteral("transferRenameTaskBtn"),
                                                quesail::ui::QuickActionIcon::Edit,
                                                topTaskCard_);

    auto *taskLabel = new QLabel(QStringLiteral("切换任务"), topTaskCard_);
    taskLabel->setStyleSheet(QStringLiteral("font-weight:600;"));
    taskSelect_ = new quesail::ui::Select(topTaskCard_);
    taskSelect_->setObjectName(QStringLiteral("transferTaskSelect"));
    taskSelect_->setProperty("elideCurrentText", true);
    taskSelect_->setMinimumWidth(200);

    newTaskButton_ = new quesail::ui::Button(QStringLiteral("新建任务"),
                                             QStringLiteral("transferNewTask"),
                                             quesail::ui::QuickActionIcon::Add,
                                             topTaskCard_);

    taskStatusBadge_ = quesail::ui::makeBadgeLabel(
        quesail::migrationTaskStatusLabel(quesail::MigrationTaskStatus::Pending),
        QStringLiteral("neutral"),
        topTaskCard_);
    taskStatusBadge_->setObjectName(QStringLiteral("transferTaskStatusBadge"));

    confirmTaskButton_ = new quesail::ui::Button(QStringLiteral("确认结果"),
                                                 QStringLiteral("transferConfirmTask"),
                                                 quesail::ui::QuickActionIcon::Check,
                                                 topTaskCard_);
    archiveTaskButton_ = new quesail::ui::Button(QStringLiteral("归档任务"),
                                                 QStringLiteral("transferArchiveTask"),
                                                 quesail::ui::QuickActionIcon::Save,
                                                 topTaskCard_);
    toggleCopilotButton_ = new quesail::ui::Button(QStringLiteral("AI 副驾驶"),
                                                   QStringLiteral("transferToggleCopilotBtn"),
                                                   quesail::ui::QuickActionIcon::Sidebar,
                                                   topTaskCard_);
    toggleCopilotButton_->setCheckable(true);
    toggleCopilotButton_->setChecked(true);

    row->addWidget(backToTaskListButton_);
    row->addWidget(taskTitleLabel_);
    row->addWidget(renameTaskButton_);
    row->addSpacing(6);
    row->addWidget(taskLabel);
    row->addWidget(taskSelect_, 1);
    row->addWidget(newTaskButton_);
    row->addWidget(taskStatusBadge_);
    row->addStretch();
    row->addWidget(confirmTaskButton_);
    row->addWidget(archiveTaskButton_);
    row->addWidget(toggleCopilotButton_);

    root->addWidget(topTaskCard_);

    connect(backToTaskListButton_, &QToolButton::clicked, this, &DataTransferPane::showTaskList);
    connect(renameTaskButton_, &QToolButton::clicked, this, &DataTransferPane::promptRenameCurrentTask);
    connect(taskSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &DataTransferPane::onTaskSelected);
    connect(newTaskButton_, &QToolButton::clicked, this, &DataTransferPane::promptCreateTaskDialog);
    connect(confirmTaskButton_, &QToolButton::clicked, this, &DataTransferPane::confirmCurrentTask);
    connect(archiveTaskButton_, &QToolButton::clicked, this, &DataTransferPane::archiveCurrentTask);
    connect(toggleCopilotButton_, &QToolButton::toggled, this, [this](bool visible) {
        if (copilotPanel_)
            copilotPanel_->setVisible(visible);
    });
}

void DataTransferPane::buildStepperBar(QVBoxLayout *root) {
    stepperCard_ = new QFrame(this);
    stepperCard_->setObjectName(QStringLiteral("transferStepperCard"));
    quesail::ui::styleCardPanel(stepperCard_);
    auto *row = new QHBoxLayout(stepperCard_);
    row->setContentsMargins(10, 6, 10, 6);
    row->setSpacing(6);

    stepButtonGroup_ = new QButtonGroup(this);
    stepButtonGroup_->setExclusive(true);

    struct StepMeta {
        QString label;
        QString key;
    };
    const QVector<StepMeta> steps = {
        {QStringLiteral("1. 连接与评估"), QStringLiteral("stepConnectAssess")},
        {QStringLiteral("2. 对象与策略"), QStringLiteral("stepObjectsPolicy")},
        {QStringLiteral("3. SQL 预览与 AI"), QStringLiteral("stepSqlPreviewAi")},
        {QStringLiteral("4. 执行监控"), QStringLiteral("stepExecutionMonitor")},
        {QStringLiteral("5. 结果与待处理"), QStringLiteral("stepResultPending")},
    };

    stepButtons_.clear();
    for (int i = 0; i < steps.size(); ++i) {
        auto *btn = new quesail::ui::Button(steps[i].label,
                                            QStringLiteral("transferStep%1").arg(i),
                                            stepperCard_);
        btn->setProperty("stepKey", steps[i].key);
        btn->setCheckable(true);
        btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        btn->setStyleSheet(QStringLiteral(
            "QToolButton { padding:5px 10px; border-radius:6px; font-weight:500; }"
            "QToolButton:checked { background:#245f96; color:#ffffff; font-weight:600; }"));
        stepButtonGroup_->addButton(btn, i);
        stepButtons_.push_back(btn);
        row->addWidget(btn);
    }

    connect(stepButtonGroup_, &QButtonGroup::idClicked, this, [this](int id) {
        setCurrentPageIndex(id);
    });

    root->addWidget(stepperCard_);
}

void DataTransferPane::buildPageConnectAssess() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageConnectAssess"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Endpoints & Schema Discovery Card
    auto *endpointCard = new QFrame(page);
    endpointCard->setObjectName(QStringLiteral("transferEndpointCard"));
    quesail::ui::styleCardPanel(endpointCard);
    auto *grid = new QGridLayout(endpointCard);
    grid->setContentsMargins(12, 10, 12, 10);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(8);

    auto *srcConnLbl = new QLabel(QStringLiteral("源连接"), endpointCard);
    srcConnLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    sourceConnSelect_ = new quesail::ui::Select(endpointCard);
    sourceConnSelect_->setObjectName(QStringLiteral("transferSourceConnection"));
    sourceConnSelect_->setProperty("elideCurrentText", true);
    sourceConnSelect_->setMinimumWidth(160);
    sourceConnSelect_->enableTextFilter();

    auto *srcSchemaLbl = new QLabel(QStringLiteral("源 Schema"), endpointCard);
    sourceSchemaSelect_ = new quesail::ui::ContextSelect(endpointCard);
    sourceSchemaSelect_->setObjectName(QStringLiteral("transferSourceSchemaSelect"));
    sourceSchemaSelect_->setEditable(false);
    sourceSchemaSelect_->setSearchPlaceholder(QStringLiteral("搜索 Schema"));
    sourceSchemaSelect_->setMinimumWidth(160);

    multiSchemaButton_ = new quesail::ui::Button(QStringLiteral("多 Schema (0)"),
                                                 QStringLiteral("transferMultiSchemaBtn"),
                                                 endpointCard);
    multiSchemaMenu_ = quesail::ui::attachToolbarMenu(multiSchemaButton_, Qt::AlignLeft);

    loadSchemasButton_ = new quesail::ui::Button(QStringLiteral("加载 Schema"),
                                                 QStringLiteral("transferLoadSchemas"),
                                                 quesail::ui::QuickActionIcon::Refresh,
                                                 endpointCard);

    swapButton_ = new quesail::ui::Button(QStringLiteral("交换"),
                                          QStringLiteral("swapTransferEndpoints"),
                                          quesail::ui::QuickActionIcon::Compare,
                                          endpointCard);

    auto *dstConnLbl = new QLabel(QStringLiteral("目标连接"), endpointCard);
    dstConnLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    targetConnSelect_ = new quesail::ui::Select(endpointCard);
    targetConnSelect_->setObjectName(QStringLiteral("transferTargetConnection"));
    targetConnSelect_->setProperty("elideCurrentText", true);
    targetConnSelect_->setMinimumWidth(160);
    targetConnSelect_->enableTextFilter();

    auto *dstSchemaLbl = new QLabel(QStringLiteral("目标 Schema"), endpointCard);
    targetSchemaSelect_ = new quesail::ui::ContextSelect(endpointCard);
    targetSchemaSelect_->setObjectName(QStringLiteral("transferTargetSchemaSelect"));
    targetSchemaSelect_->setEditable(false);
    targetSchemaSelect_->setSearchPlaceholder(QStringLiteral("搜索 Schema"));
    targetSchemaSelect_->setMinimumWidth(160);

    newTargetSchemaButton_ = new quesail::ui::Button(QStringLiteral("新建目标 Schema"),
                                                     QStringLiteral("transferNewTargetSchema"),
                                                     quesail::ui::QuickActionIcon::Add,
                                                     endpointCard);

    targetStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未选择"), QStringLiteral("neutral"), endpointCard);
    targetStatusBadge_->setObjectName(QStringLiteral("transferTargetStatusBadge"));

    grid->addWidget(srcConnLbl, 0, 0);
    grid->addWidget(sourceConnSelect_, 0, 1);
    grid->addWidget(srcSchemaLbl, 0, 2);
    grid->addWidget(sourceSchemaSelect_, 0, 3);
    grid->addWidget(multiSchemaButton_, 0, 4);
    grid->addWidget(loadSchemasButton_, 0, 5);

    grid->addWidget(dstConnLbl, 1, 0);
    grid->addWidget(targetConnSelect_, 1, 1);
    grid->addWidget(dstSchemaLbl, 1, 2);
    grid->addWidget(targetSchemaSelect_, 1, 3);
    grid->addWidget(newTargetSchemaButton_, 1, 4);
    auto *dstRight = new QHBoxLayout;
    dstRight->setContentsMargins(0, 0, 0, 0);
    dstRight->setSpacing(6);
    dstRight->addWidget(targetStatusBadge_);
    dstRight->addWidget(swapButton_);
    grid->addLayout(dstRight, 1, 5);

    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);
    layout->addWidget(endpointCard);

    // 2. Checkpoint Resume Card
    checkpointCard_ = new QFrame(page);
    checkpointCard_->setObjectName(QStringLiteral("transferCheckpointCard"));
    quesail::ui::styleCardPanel(checkpointCard_);
    auto *ckptRow = new QHBoxLayout(checkpointCard_);
    ckptRow->setContentsMargins(12, 7, 12, 7);
    ckptRow->setSpacing(8);

    auto *ckptLbl = new QLabel(QStringLiteral("断点续传"), checkpointCard_);
    ckptLbl->setStyleSheet(QStringLiteral("font-weight:600;"));
    checkpointSelect_ = new quesail::ui::Select(checkpointCard_);
    checkpointSelect_->setObjectName(QStringLiteral("transferCheckpointSelect"));
    checkpointSelect_->setProperty("elideCurrentText", true);
    resumeCheckpointButton_ = new quesail::ui::Button(QStringLiteral("恢复断点"),
                                                      QStringLiteral("transferResumeCheckpoint"),
                                                      quesail::ui::QuickActionIcon::Run,
                                                      checkpointCard_);
    deleteCheckpointButton_ = new quesail::ui::Button(QStringLiteral("删除断点"),
                                                      QStringLiteral("transferDeleteCheckpoint"),
                                                      quesail::ui::QuickActionIcon::Remove,
                                                      checkpointCard_);
    ckptRow->addWidget(ckptLbl);
    ckptRow->addWidget(checkpointSelect_, 1);
    ckptRow->addWidget(resumeCheckpointButton_);
    ckptRow->addWidget(deleteCheckpointButton_);
    layout->addWidget(checkpointCard_);

    // 3. Assessment Tabs Card
    auto *assessCard = new QFrame(page);
    assessCard->setObjectName(QStringLiteral("transferAssessCard"));
    quesail::ui::styleCardPanel(assessCard);
    auto *assessLayout = new QVBoxLayout(assessCard);
    assessLayout->setContentsMargins(12, 10, 12, 10);
    assessLayout->setSpacing(8);

    auto *badgeRow = new QHBoxLayout;
    badgeRow->setSpacing(6);
    portraitEngineBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("引擎：未采集"), QStringLiteral("neutral"), assessCard);
    portraitCharsetBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("字符集：-"), QStringLiteral("neutral"), assessCard);
    portraitInstanceBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("实例：-"), QStringLiteral("neutral"), assessCard);
    portraitSizeBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("规模：-"), QStringLiteral("neutral"), assessCard);

    portraitFilterSelect_ = new quesail::ui::Select(assessCard);
    portraitFilterSelect_->setObjectName(QStringLiteral("transferPortraitFilter"));
    portraitFilterSelect_->addItem(QStringLiteral("全部画像与风险"), QStringLiteral("all"));
    portraitFilterSelect_->addItem(QStringLiteral("仅兼容性风险"), QStringLiteral("risk"));
    portraitFilterSelect_->addItem(QStringLiteral("Top 大表"), QStringLiteral("large"));
    portraitFilterSelect_->addItem(QStringLiteral("含 LOB 字段表"), QStringLiteral("lob"));
    portraitFilterSelect_->addItem(QStringLiteral("分区表"), QStringLiteral("partition"));
    portraitFilterSelect_->addItem(QStringLiteral("无主键表"), QStringLiteral("nopk"));
    portraitFilterSelect_->addItem(QStringLiteral("含触发器表"), QStringLiteral("trigger"));
    portraitFilterSelect_->addItem(QStringLiteral("外键循环引用"), QStringLiteral("circular_fk"));

    badgeRow->addWidget(portraitEngineBadge_);
    badgeRow->addWidget(portraitCharsetBadge_);
    badgeRow->addWidget(portraitInstanceBadge_);
    badgeRow->addWidget(portraitSizeBadge_);
    badgeRow->addStretch();
    badgeRow->addWidget(new QLabel(QStringLiteral("筛选"), assessCard));
    badgeRow->addWidget(portraitFilterSelect_);
    assessLayout->addLayout(badgeRow);

    assessTabs_ = new QTabWidget(assessCard);
    assessTabs_->setObjectName(QStringLiteral("transferAssessTabs"));

    portraitTableModel_ = new PortraitDetailModel(this);
    portraitTableView_ = new QTableView(assessTabs_);
    portraitTableView_->setObjectName(QStringLiteral("transferPortraitTable"));
    portraitTableView_->setModel(portraitTableModel_);
    portraitTableView_->setAlternatingRowColors(true);
    portraitTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    portraitTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    portraitTableView_->verticalHeader()->setVisible(false);
    portraitTableView_->horizontalHeader()->setStretchLastSection(true);
    assessTabs_->addTab(portraitTableView_, QStringLiteral("源库画像明细"));

    targetPortraitTab_ = new QWidget(assessTabs_);
    targetPortraitTab_->setObjectName(QStringLiteral("transferTargetPortraitTab"));
    auto *targetTabLayout = new QVBoxLayout(targetPortraitTab_);
    targetTabLayout->setContentsMargins(0, 6, 0, 0);
    targetTabLayout->setSpacing(6);

    auto *targetCtrlRow = new QHBoxLayout;
    targetCtrlRow->setSpacing(8);
    auto *overheadLabel = new QLabel(QStringLiteral("索引膨胀系数"), targetPortraitTab_);
    indexOverheadSpin_ = new quesail::ui::DecimalInput(targetPortraitTab_);
    indexOverheadSpin_->setObjectName(QStringLiteral("transferIndexOverhead"));
    indexOverheadSpin_->setRange(1.00, 3.00);
    indexOverheadSpin_->setSingleStep(0.10);
    indexOverheadSpin_->setDecimals(2);
    indexOverheadSpin_->setValue(1.30);

    targetSpaceBadge_ = quesail::ui::makeBadgeLabel(
        QStringLiteral("空间评估：未评估"), QStringLiteral("neutral"), targetPortraitTab_);
    targetSpaceBadge_->setObjectName(QStringLiteral("transferTargetSpaceBadge"));

    collectTargetPortraitButton_ = new quesail::ui::Button(QStringLiteral("采集目标库画像"),
                                                           QStringLiteral("transferCollectTargetPortrait"),
                                                           quesail::ui::QuickActionIcon::Bi,
                                                           targetPortraitTab_);
    targetCtrlRow->addWidget(overheadLabel);
    targetCtrlRow->addWidget(indexOverheadSpin_);
    targetCtrlRow->addWidget(targetSpaceBadge_);
    targetCtrlRow->addStretch();
    targetCtrlRow->addWidget(collectTargetPortraitButton_);
    targetTabLayout->addLayout(targetCtrlRow);

    targetPortraitSummaryText_ = new QPlainTextEdit(targetPortraitTab_);
    targetPortraitSummaryText_->setObjectName(QStringLiteral("transferTargetPortraitSummary"));
    targetPortraitSummaryText_->setReadOnly(true);
    targetPortraitSummaryText_->setPlaceholderText(
        QStringLiteral("点击「采集目标库画像」或「执行迁移前检查」查看目标端存在性、字符集对比、可用空间与容量评估"));
    targetTabLayout->addWidget(targetPortraitSummaryText_, 1);
    assessTabs_->addTab(targetPortraitTab_, QStringLiteral("目标库画像 (S2)"));

    strategyText_ = new QPlainTextEdit(assessTabs_);
    strategyText_->setObjectName(QStringLiteral("transferStrategyText"));
    strategyText_->setReadOnly(true);
    strategyText_->setPlaceholderText(QStringLiteral("点击「采集源库画像」或「生成策略并下一步」生成目标库初始化建议、依赖迁移顺序与耗时估算"));
    assessTabs_->addTab(strategyText_, QStringLiteral("智能迁移策略"));

    preCheckTab_ = new QWidget(assessTabs_);
    auto *preCheckLayout = new QVBoxLayout(preCheckTab_);
    preCheckLayout->setContentsMargins(0, 6, 0, 0);
    preCheckLayout->setSpacing(6);
    auto *preCheckSplitter = new QSplitter(Qt::Horizontal, preCheckTab_);

    preCheckModel_ = new PreCheckModel(this);
    preCheckModel_->setItems(&currentPreChecks_);
    preCheckTableView_ = new QTableView(preCheckSplitter);
    preCheckTableView_->setObjectName(QStringLiteral("transferPreCheckTable"));
    preCheckTableView_->setModel(preCheckModel_);
    preCheckTableView_->setAlternatingRowColors(true);
    preCheckTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    preCheckTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    preCheckTableView_->verticalHeader()->setVisible(false);
    preCheckTableView_->horizontalHeader()->setStretchLastSection(true);

    auto *preRight = new QWidget(preCheckSplitter);
    auto *preRightLayout = new QVBoxLayout(preRight);
    preRightLayout->setContentsMargins(6, 0, 0, 0);
    preRightLayout->setSpacing(6);
    preCheckDetailText_ = new QPlainTextEdit(preRight);
    preCheckDetailText_->setReadOnly(true);
    preCheckDetailText_->setPlaceholderText(QStringLiteral("选中一条迁移前检查项查看详细诊断与处理建议"));
    overridePreCheckButton_ = new quesail::ui::Button(QStringLiteral("强制忽略选中阻塞项"),
                                                      QStringLiteral("transferOverridePreCheck"),
                                                      quesail::ui::QuickActionIcon::Check,
                                                      preRight);
    preRightLayout->addWidget(preCheckDetailText_, 1);
    preRightLayout->addWidget(overridePreCheckButton_, 0, Qt::AlignRight);
    preCheckSplitter->setStretchFactor(0, 3);
    preCheckSplitter->setStretchFactor(1, 2);
    preCheckLayout->addWidget(preCheckSplitter, 1);
    assessTabs_->addTab(preCheckTab_, QStringLiteral("迁移前检查"));

    assessLayout->addWidget(assessTabs_, 1);
    layout->addWidget(assessCard, 1);

    // 4. Bottom Action Bar
    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    collectPortraitButton_ = new quesail::ui::Button(QStringLiteral("采集源库画像"),
                                                     QStringLiteral("transferCollectPortrait"),
                                                     quesail::ui::QuickActionIcon::Bi,
                                                     page);
    preCheckButton_ = new quesail::ui::Button(QStringLiteral("执行迁移前检查"),
                                              QStringLiteral("transferRunPreChecks"),
                                              quesail::ui::QuickActionIcon::Check,
                                              page);
    exportAssessmentPdfButton_ = new quesail::ui::Button(QStringLiteral("导出评估报告 PDF"),
                                                         QStringLiteral("transferExportAssessPdf"),
                                                         quesail::ui::QuickActionIcon::Export,
                                                         page);
    exportAssessmentDocxButton_ = new quesail::ui::Button(QStringLiteral("导出评估报告 Word"),
                                                          QStringLiteral("transferExportAssessDocx"),
                                                          quesail::ui::QuickActionIcon::Export,
                                                          page);
    aiAssessButton_ = new quesail::ui::Button(QStringLiteral("AI 深度评估与预检解读"),
                                              QStringLiteral("transferAiAssess"),
                                              quesail::ui::QuickActionIcon::Message,
                                              page);
    applyAiStrategyButton_ = new quesail::ui::Button(QStringLiteral("应用 AI 建议配置"),
                                                     QStringLiteral("transferApplyAiStrategy"),
                                                     quesail::ui::QuickActionIcon::Check,
                                                     page);
    skipAssessButton_ = new quesail::ui::Button(QStringLiteral("跳过评估进入选表"),
                                                QStringLiteral("transferSkipAssess"),
                                                quesail::ui::QuickActionIcon::Next,
                                                page);
    assessNextButton_ = new quesail::ui::PushButton(QStringLiteral("生成策略并下一步"), page);
    assessNextButton_->setObjectName(QStringLiteral("transferAssessNext"));
    assessNextButton_->setProperty("primary", true);

    actionRow->addWidget(collectPortraitButton_);
    actionRow->addWidget(preCheckButton_);
    actionRow->addWidget(aiAssessButton_);
    actionRow->addWidget(applyAiStrategyButton_);
    actionRow->addWidget(exportAssessmentPdfButton_);
    actionRow->addWidget(exportAssessmentDocxButton_);
    actionRow->addStretch();
    actionRow->addWidget(skipAssessButton_);
    actionRow->addWidget(assessNextButton_);
    layout->addLayout(actionRow);

    pageStack_->addWidget(page);

    // Signals for Page 1
    connect(sourceConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onConnectionChanged(Side::Source);
    });
    connect(targetConnSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onConnectionChanged(Side::Target);
        if (const auto dst = findProfile(currentProfileId(Side::Target));
            dst && (dst->secretsLoaded || dst->savePassword ||
                    dst->credentialSource != quesail::CredentialSource::Prompt ||
                    quesail::isFileDatabase(dst->driver))) {
            loadTargetSchemas();
        } else {
            refreshTargetInspection();
        }
    });
    connect(sourceSchemaSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const QString schema = sourceSchemaSelect_->currentData().toString();
        if (!schema.isEmpty() && checkedSourceSchemas_.size() <= 1) {
            checkedSourceSchemas_.clear();
            checkedSourceSchemas_.insert(schema);
            rebuildMultiSchemaMenu();
            syncMultiSchemaButtonLabel();
        }
        if (!schema.isEmpty() && targetSchemaSelect_->findData(schema) < 0) {
            QSignalBlocker b(targetSchemaSelect_);
            targetSchemaSelect_->addItem(
                quesail::ui::objectIcon(QStringLiteral("schema")),
                quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(schema),
                schema);
        }
        updateActionStates();
    });
    connect(targetSchemaSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshTargetInspection();
        updateActionStates();
    });
    connect(loadSchemasButton_, &QToolButton::clicked, this, [this] { loadSourceSchemas(false); });
    connect(newTargetSchemaButton_, &QToolButton::clicked, this, &DataTransferPane::promptCustomTargetSchema);
    connect(swapButton_, &QToolButton::clicked, this, &DataTransferPane::swapSides);
    connect(resumeCheckpointButton_, &QToolButton::clicked, this, &DataTransferPane::resumeSelectedCheckpoint);
    connect(deleteCheckpointButton_, &QToolButton::clicked, this, &DataTransferPane::deleteSelectedCheckpoint);
    connect(portraitFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshPortraitView();
    });
    connect(indexOverheadSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double) { onIndexOverheadChanged(); });
    connect(collectTargetPortraitButton_, &QToolButton::clicked,
            this, &DataTransferPane::collectTargetPortraitAsync);
    connect(preCheckTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &current, const QModelIndex &) {
        const auto *item = current.isValid() ? preCheckModel_->itemAt(current.row()) : nullptr;
        preCheckDetailText_->setPlainText(item ? item->detail : QString{});
        updateActionStates();
    });
    connect(overridePreCheckButton_, &QToolButton::clicked, this, &DataTransferPane::forceOverrideSelectedPreCheck);
    connect(collectPortraitButton_, &QToolButton::clicked, this, [this] { collectPortraitAndStrategy(false); });
    connect(preCheckButton_, &QToolButton::clicked, this, &DataTransferPane::runPreChecksAsync);
    connect(aiAssessButton_, &QToolButton::clicked, this, &DataTransferPane::runAiAssessmentAnalysisAsync);
    connect(applyAiStrategyButton_, &QToolButton::clicked, this, &DataTransferPane::applyLastAiStrategyPatch);
    connect(exportAssessmentPdfButton_, &QToolButton::clicked, this, &DataTransferPane::exportAssessmentPdf);
    connect(exportAssessmentDocxButton_, &QToolButton::clicked, this, &DataTransferPane::exportAssessmentDocx);
    connect(skipAssessButton_, &QToolButton::clicked, this, [this] {
        setCurrentPageIndex(PageObjectsPolicy);
        if (currentPlan_.objects.isEmpty())
            planObjectsAsync(false);
    });
    connect(assessNextButton_, &QPushButton::clicked, this, [this] { collectPortraitAndStrategy(true); });
}

void DataTransferPane::buildPageObjectsPolicy() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageObjectsPolicy"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Policy & Filter Card
    auto *policyCard = new QFrame(page);
    quesail::ui::styleCardPanel(policyCard);
    auto *policyLayout = new QHBoxLayout(policyCard);
    policyLayout->setContentsMargins(12, 8, 12, 8);
    policyLayout->setSpacing(8);

    selectionModeSelect_ = new quesail::ui::Select(policyCard);
    selectionModeSelect_->setObjectName(QStringLiteral("transferSelectionMode"));
    selectionModeSelect_->addItem(selectionModeLabel(quesail::ObjectSelectionMode::AllLive),
                                  static_cast<int>(quesail::ObjectSelectionMode::AllLive));
    selectionModeSelect_->addItem(selectionModeLabel(quesail::ObjectSelectionMode::Snapshot),
                                  static_cast<int>(quesail::ObjectSelectionMode::Snapshot));
    selectionModeSelect_->addItem(selectionModeLabel(quesail::ObjectSelectionMode::Custom),
                                  static_cast<int>(quesail::ObjectSelectionMode::Custom));

    objectConflictSelect_ = new quesail::ui::Select(policyCard);
    objectConflictSelect_->setObjectName(QStringLiteral("transferObjectConflict"));
    objectConflictSelect_->addItem(objectConflictLabel(quesail::ObjectConflictPolicy::Overwrite),
                                   static_cast<int>(quesail::ObjectConflictPolicy::Overwrite));
    objectConflictSelect_->addItem(objectConflictLabel(quesail::ObjectConflictPolicy::Skip),
                                   static_cast<int>(quesail::ObjectConflictPolicy::Skip));
    objectConflictSelect_->addItem(objectConflictLabel(quesail::ObjectConflictPolicy::Rename),
                                   static_cast<int>(quesail::ObjectConflictPolicy::Rename));

    dataConflictSelect_ = new quesail::ui::Select(policyCard);
    dataConflictSelect_->setObjectName(QStringLiteral("transferDataConflict"));
    dataConflictSelect_->addItem(dataConflictLabel(quesail::DataConflictPolicy::TruncateAndInsert),
                                 static_cast<int>(quesail::DataConflictPolicy::TruncateAndInsert));
    dataConflictSelect_->addItem(dataConflictLabel(quesail::DataConflictPolicy::Append),
                                 static_cast<int>(quesail::DataConflictPolicy::Append));
    dataConflictSelect_->addItem(dataConflictLabel(quesail::DataConflictPolicy::UpsertByPrimaryKey),
                                 static_cast<int>(quesail::DataConflictPolicy::UpsertByPrimaryKey));

    objectSearchInput_ = new quesail::ui::TextInput(policyCard);
    objectSearchInput_->setObjectName(QStringLiteral("transferObjectSearch"));
    objectSearchInput_->setPlaceholderText(QStringLiteral("搜索对象名称或 Schema"));
    objectSearchInput_->setClearButtonEnabled(true);
    objectSearchInput_->setMinimumWidth(140);

    planObjectsButton_ = new quesail::ui::Button(QStringLiteral("重新扫描对象"),
                                                 QStringLiteral("transferPlanObjects"),
                                                 quesail::ui::QuickActionIcon::Refresh,
                                                 policyCard);
    selectAllButton_ = new quesail::ui::Button(QStringLiteral("全选可见"),
                                               QStringLiteral("transferSelectAllObjects"),
                                               quesail::ui::QuickActionIcon::SelectAll,
                                               policyCard);
    deselectAllButton_ = new quesail::ui::Button(QStringLiteral("取消可见"),
                                                 QStringLiteral("transferDeselectAllObjects"),
                                                 quesail::ui::QuickActionIcon::Disable,
                                                 policyCard);

    policyLayout->addWidget(new QLabel(QStringLiteral("模式"), policyCard));
    policyLayout->addWidget(selectionModeSelect_);
    policyLayout->addWidget(new QLabel(QStringLiteral("对象冲突"), policyCard));
    policyLayout->addWidget(objectConflictSelect_);
    policyLayout->addWidget(new QLabel(QStringLiteral("数据冲突"), policyCard));
    policyLayout->addWidget(dataConflictSelect_);
    policyLayout->addWidget(objectSearchInput_, 1);
    policyLayout->addWidget(planObjectsButton_);
    policyLayout->addWidget(selectAllButton_);
    policyLayout->addWidget(deselectAllButton_);
    layout->addWidget(policyCard);

    // 1b. Column Length Policy & Split/Trigger Policy Card
    auto *lengthPolicyCard = new QFrame(page);
    lengthPolicyCard->setObjectName(QStringLiteral("transferLengthPolicyCard"));
    quesail::ui::styleCardPanel(lengthPolicyCard);
    auto *lpOuter = new QVBoxLayout(lengthPolicyCard);
    lpOuter->setContentsMargins(12, 7, 12, 7);
    lpOuter->setSpacing(6);

    auto *lpRow = new QHBoxLayout;
    lpRow->setSpacing(8);
    lengthMultiplierSelect_ = new quesail::ui::Select(lengthPolicyCard);
    lengthMultiplierSelect_->setObjectName(QStringLiteral("transferLengthMultiplier"));
    lengthMultiplierSelect_->addItem(QStringLiteral("1.0x 原样"), 1.0);
    lengthMultiplierSelect_->addItem(QStringLiteral("1.5x 扩容"), 1.5);
    lengthMultiplierSelect_->addItem(QStringLiteral("2.0x 扩容"), 2.0);
    lengthMultiplierSelect_->addItem(QStringLiteral("3.0x 扩容"), 3.0);

    promoteOverLimitCheck_ = new quesail::ui::CheckBox(QStringLiteral("超长自动升 TEXT/CLOB"), lengthPolicyCard);
    promoteOverLimitCheck_->setObjectName(QStringLiteral("transferPromoteOverLimit"));
    promoteOverLimitCheck_->setChecked(true);

    widenCharToVarcharCheck_ = new quesail::ui::CheckBox(QStringLiteral("CHAR 转 VARCHAR"), lengthPolicyCard);
    widenCharToVarcharCheck_->setObjectName(QStringLiteral("transferWidenChar"));
    widenCharToVarcharCheck_->setChecked(false);

    applyLengthPolicyButton_ = new quesail::ui::Button(QStringLiteral("应用长度与命名策略"),
                                                       QStringLiteral("transferApplyLengthPolicy"),
                                                       quesail::ui::QuickActionIcon::Check,
                                                       lengthPolicyCard);

    lpRow->addWidget(new QLabel(QStringLiteral("字段长度策略"), lengthPolicyCard));
    lpRow->addWidget(lengthMultiplierSelect_);
    lpRow->addWidget(promoteOverLimitCheck_);
    lpRow->addWidget(widenCharToVarcharCheck_);
    lpRow->addStretch();
    lpRow->addWidget(applyLengthPolicyButton_);

    auto *structRow = new QHBoxLayout;
    structRow->setSpacing(10);
    identifierCaseSelect_ = new quesail::ui::Select(lengthPolicyCard);
    identifierCaseSelect_->setObjectName(QStringLiteral("transferIdentifierCasePolicy"));
    identifierCaseSelect_->addItem(QStringLiteral("保持源库原样"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::Preserve));
    identifierCaseSelect_->addItem(QStringLiteral("按目标库默认（达梦/Oracle大写、PG小写）"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::TargetDefault));
    identifierCaseSelect_->addItem(QStringLiteral("目标标识全小写"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::LowerCase));
    identifierCaseSelect_->addItem(QStringLiteral("目标标识全大写"),
                                   static_cast<int>(quesail::IdentifierCasePolicy::UpperCase));

    caseSensitiveCheck_ = new quesail::ui::CheckBox(QStringLiteral("大小写敏感匹配"), lengthPolicyCard);
    caseSensitiveCheck_->setObjectName(QStringLiteral("transferCaseSensitiveCheck"));
    caseSensitiveCheck_->setChecked(false);

    splitConstraintsCheck_ = new quesail::ui::CheckBox(QStringLiteral("拆分表结构并延后补全索引/外键"), lengthPolicyCard);
    splitConstraintsCheck_->setObjectName(QStringLiteral("transferSplitConstraints"));
    splitConstraintsCheck_->setChecked(true);

    disableTriggersCheck_ = new quesail::ui::CheckBox(QStringLiteral("数据迁移期间禁用触发器"), lengthPolicyCard);
    disableTriggersCheck_->setObjectName(QStringLiteral("transferDisableTriggers"));
    disableTriggersCheck_->setChecked(true);

    structRow->addWidget(new QLabel(QStringLiteral("标识命名策略"), lengthPolicyCard));
    structRow->addWidget(identifierCaseSelect_);
    structRow->addWidget(caseSensitiveCheck_);
    structRow->addWidget(splitConstraintsCheck_);
    structRow->addWidget(disableTriggersCheck_);
    structRow->addStretch();

    lpOuter->addLayout(lpRow);
    lpOuter->addLayout(structRow);
    layout->addWidget(lengthPolicyCard);

    // 2. Main Splitter: Object Tree (Left) + Object Grid & Recordset Slicing (Right)
    auto *splitter = new QSplitter(Qt::Horizontal, page);
    splitter->setChildrenCollapsible(false);

    auto *treeCard = new QFrame(splitter);
    quesail::ui::styleCardPanel(treeCard);
    auto *treeLayout = new QVBoxLayout(treeCard);
    treeLayout->setContentsMargins(6, 6, 6, 6);
    objectTree_ = new QTreeWidget(treeCard);
    objectTree_->setObjectName(QStringLiteral("transferObjectTree"));
    objectTree_->setHeaderLabel(QStringLiteral("对象分组导航"));
    objectTree_->setMinimumWidth(190);
    treeLayout->addWidget(objectTree_, 1);

    auto *rightPane = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(8);

    auto *tableCard = new QFrame(rightPane);
    quesail::ui::styleCardPanel(tableCard);
    auto *tableLayout = new QVBoxLayout(tableCard);
    tableLayout->setContentsMargins(8, 8, 8, 8);
    objectModel_ = new ObjectPlanModel(false, this);
    objectTableView_ = new QTableView(tableCard);
    objectTableView_->setObjectName(QStringLiteral("transferObjectTable"));
    objectTableView_->setModel(objectModel_);
    objectTableView_->setAlternatingRowColors(true);
    objectTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    objectTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    objectTableView_->verticalHeader()->setVisible(false);
    objectTableView_->horizontalHeader()->setStretchLastSection(true);
    objectTableView_->setColumnWidth(0, 46);
    objectTableView_->setColumnWidth(1, 128);
    objectTableView_->setColumnWidth(2, 92);
    objectTableView_->setColumnWidth(3, 170);
    objectTableView_->setColumnWidth(4, 86);
    objectTableView_->setColumnWidth(5, 150);
    objectTableView_->setColumnWidth(6, 130);
    tableLayout->addWidget(objectTableView_, 1);
    rightLayout->addWidget(tableCard, 1);

    // Table Filter & Big-Table Recordset Slicing Card
    auto *sliceCard = new QFrame(rightPane);
    quesail::ui::styleCardPanel(sliceCard);
    auto *sliceLayout = new QGridLayout(sliceCard);
    sliceLayout->setContentsMargins(10, 8, 10, 8);
    sliceLayout->setHorizontalSpacing(8);
    sliceLayout->setVerticalSpacing(6);

    tableWhereInput_ = new quesail::ui::TextInput(sliceCard);
    tableWhereInput_->setObjectName(QStringLiteral("transferTableWhere"));
    tableWhereInput_->setPlaceholderText(QStringLiteral("可选 WHERE 条件，例如 status = 1"));

    splitColumnInput_ = new quesail::ui::TextInput(sliceCard);
    splitColumnInput_->setObjectName(QStringLiteral("transferSplitColumn"));
    splitColumnInput_->setPlaceholderText(QStringLiteral("分片列，例如 id"));

    splitStartInput_ = new quesail::ui::TextInput(sliceCard);
    splitStartInput_->setObjectName(QStringLiteral("transferSplitStart"));
    splitStartInput_->setPlaceholderText(QStringLiteral("起始值"));

    splitEndInput_ = new quesail::ui::TextInput(sliceCard);
    splitEndInput_->setObjectName(QStringLiteral("transferSplitEnd"));
    splitEndInput_->setPlaceholderText(QStringLiteral("结束值"));

    splitChunksInput_ = new quesail::ui::NumberInput(sliceCard);
    splitChunksInput_->setObjectName(QStringLiteral("transferSplitChunks"));
    splitChunksInput_->setRange(1, 256);
    splitChunksInput_->setValue(1);
    splitChunksInput_->setSuffix(QStringLiteral(" 片"));

    applyTableFilterButton_ = new quesail::ui::Button(QStringLiteral("应用过滤与分片"),
                                                      QStringLiteral("transferApplyTableFilter"),
                                                      quesail::ui::QuickActionIcon::Filter,
                                                      sliceCard);

    sliceLayout->addWidget(new QLabel(QStringLiteral("记录过滤 WHERE"), sliceCard), 0, 0);
    sliceLayout->addWidget(tableWhereInput_, 0, 1, 1, 5);
    sliceLayout->addWidget(applyTableFilterButton_, 0, 6);

    sliceLayout->addWidget(new QLabel(QStringLiteral("大表分片列"), sliceCard), 1, 0);
    sliceLayout->addWidget(splitColumnInput_, 1, 1);
    sliceLayout->addWidget(new QLabel(QStringLiteral("范围"), sliceCard), 1, 2);
    sliceLayout->addWidget(splitStartInput_, 1, 3);
    sliceLayout->addWidget(splitEndInput_, 1, 4);
    sliceLayout->addWidget(splitChunksInput_, 1, 5);
    sliceLayout->setColumnStretch(1, 1);
    sliceLayout->setColumnStretch(3, 1);
    sliceLayout->setColumnStretch(4, 1);

    rightLayout->addWidget(sliceCard);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 4);
    layout->addWidget(splitter, 1);

    // 3. Bottom Summary & Navigation Bar
    auto *bottomRow = new QHBoxLayout;
    bottomRow->setSpacing(8);
    page2SelectedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("已选 0 个对象"), QStringLiteral("neutral"), page);
    page2SizeBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("预计数据量：0 B"), QStringLiteral("neutral"), page);
    page2EstimateBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("预估耗时：待评估"), QStringLiteral("neutral"), page);

    auto *backBtn = new quesail::ui::Button(QStringLiteral("上一步"), QStringLiteral("transferPage2Back"),
                                            quesail::ui::QuickActionIcon::Previous, page);
    toPreviewButton_ = new quesail::ui::PushButton(QStringLiteral("下一步：SQL 预览与 AI"), page);
    toPreviewButton_->setObjectName(QStringLiteral("transferToPreview"));
    toPreviewButton_->setProperty("primary", true);

    bottomRow->addWidget(page2SelectedBadge_);
    bottomRow->addWidget(page2SizeBadge_);
    bottomRow->addWidget(page2EstimateBadge_);
    bottomRow->addStretch();
    bottomRow->addWidget(backBtn);
    bottomRow->addWidget(toPreviewButton_);
    layout->addLayout(bottomRow);

    pageStack_->addWidget(page);

    // Signals for Page 2
    connect(selectionModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onSelectionModeChanged(); });
    connect(objectConflictSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onConflictPolicyChanged(); });
    connect(dataConflictSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { onConflictPolicyChanged(); });
    connect(objectSearchInput_, &QLineEdit::textChanged, this, [this](const QString &) { applyObjectFilters(); });
    connect(objectTree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int) {
        onObjectTreeClicked(item);
    });
    connect(planObjectsButton_, &QToolButton::clicked, this, [this] { planObjectsAsync(false); });
    connect(selectAllButton_, &QToolButton::clicked, this, [this] { selectAllVisibleObjects(true); });
    connect(deselectAllButton_, &QToolButton::clicked, this, [this] { selectAllVisibleObjects(false); });
    connect(objectModel_, &QAbstractItemModel::dataChanged, this, [this] {
        updatePage2SummaryBadges();
        updateActionStates();
    });
    connect(objectTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onSelectedObjectChanged(); });
    connect(applyTableFilterButton_, &QToolButton::clicked, this, &DataTransferPane::applySelectedTableFilterConfig);
    connect(identifierCaseSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyLengthPolicyToPlan(); });
    connect(caseSensitiveCheck_, &QCheckBox::toggled,
            this, [this](bool) { applyLengthPolicyToPlan(); });
    connect(applyLengthPolicyButton_, &QToolButton::clicked, this, &DataTransferPane::applyLengthPolicyToPlan);
    connect(backBtn, &QToolButton::clicked, this, [this] { setCurrentPageIndex(PageConnectAssess); });
    connect(toPreviewButton_, &QPushButton::clicked, this, [this] {
        if (currentPlan_.objects.isEmpty()) {
            planObjectsAsync(true);
            return;
        }
        setCurrentPageIndex(PageSqlPreviewAi);
    });
}

void DataTransferPane::buildPageSqlPreviewAi() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageSqlPreviewAi"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto *mainSplitter = new QSplitter(Qt::Horizontal, page);
    mainSplitter->setChildrenCollapsible(false);

    // Left object list
    auto *leftCard = new QFrame(mainSplitter);
    quesail::ui::styleCardPanel(leftCard);
    auto *leftLayout = new QVBoxLayout(leftCard);
    leftLayout->setContentsMargins(8, 8, 8, 8);
    leftLayout->setSpacing(6);

    previewFilterSelect_ = new quesail::ui::Select(leftCard);
    previewFilterSelect_->setObjectName(QStringLiteral("transferPreviewFilter"));
    previewFilterSelect_->addItem(QStringLiteral("全部已选对象"), QStringLiteral(""));
    previewFilterSelect_->addItem(QStringLiteral("1. 序列与自定义类型"), QStringLiteral("stage1"));
    previewFilterSelect_->addItem(QStringLiteral("2. 基础表结构与主键"), QStringLiteral("stage2"));
    previewFilterSelect_->addItem(QStringLiteral("3. 表数据批量迁移"), QStringLiteral("stage3"));
    previewFilterSelect_->addItem(QStringLiteral("4. 外键约束与二级索引"), QStringLiteral("stage4"));
    previewFilterSelect_->addItem(QStringLiteral("5. 视图与物化视图"), QStringLiteral("stage5"));
    previewFilterSelect_->addItem(QStringLiteral("6. 函数、存储过程与程序包"), QStringLiteral("stage6"));
    previewFilterSelect_->addItem(QStringLiteral("7. 触发器与 DBLink"), QStringLiteral("stage7"));
    previewFilterSelect_->addItem(QStringLiteral("警告或需人工处理"), QStringLiteral("attention"));

    previewObjectModel_ = new ObjectPlanModel(true, this);
    previewObjectListView_ = new QTableView(leftCard);
    previewObjectListView_->setObjectName(QStringLiteral("transferPreviewObjectList"));
    previewObjectListView_->setModel(previewObjectModel_);
    previewObjectListView_->setAlternatingRowColors(true);
    previewObjectListView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    previewObjectListView_->setSelectionMode(QAbstractItemView::SingleSelection);
    previewObjectListView_->verticalHeader()->setVisible(false);
    previewObjectListView_->horizontalHeader()->setStretchLastSection(true);
    previewObjectListView_->setMinimumWidth(220);

    leftLayout->addWidget(previewFilterSelect_);
    leftLayout->addWidget(previewObjectListView_, 1);

    // Right preview + AI panel
    auto *rightPane = new QWidget(mainSplitter);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(6);

    auto *toolbarCard = new QFrame(rightPane);
    quesail::ui::styleCardPanel(toolbarCard);
    auto *tbLayout = new QHBoxLayout(toolbarCard);
    tbLayout->setContentsMargins(10, 6, 10, 6);
    tbLayout->setSpacing(6);

    previewDialectBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("方言待定"), QStringLiteral("neutral"), toolbarCard);
    previewStatusBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("未选择对象"), QStringLiteral("neutral"), toolbarCard);
    saveDdlEditButton_ = new quesail::ui::Button(QStringLiteral("保存 DDL 修改"), QStringLiteral("transferSaveDdlEdit"),
                                                 quesail::ui::QuickActionIcon::Save, toolbarCard);
    applyDegradedButton_ = new quesail::ui::Button(QStringLiteral("采用降级方案"), QStringLiteral("transferApplyDegraded"),
                                                   quesail::ui::QuickActionIcon::Check, toolbarCard);
    applyDegradedButton_->hide();
    revertDdlButton_ = new quesail::ui::Button(QStringLiteral("还原自动转换"), QStringLiteral("transferRevertDdl"),
                                               quesail::ui::QuickActionIcon::Undo, toolbarCard);
    copyDdlButton_ = new quesail::ui::Button(QStringLiteral("复制目标 DDL"), QStringLiteral("transferCopyDdl"),
                                             quesail::ui::QuickActionIcon::Copy, toolbarCard);
    copyPreviewDiagnosticButton_ = new quesail::ui::Button(QStringLiteral("复制完整诊断"),
                                                           QStringLiteral("transferCopyPreviewDiagnostic"),
                                                           quesail::ui::QuickActionIcon::Copy, toolbarCard);
    aiSuggestButton_ = new quesail::ui::Button(QStringLiteral("获取 AI 建议"), QStringLiteral("transferAiSuggest"),
                                               quesail::ui::QuickActionIcon::Repair, toolbarCard);
    adversarialRefineButton_ = new quesail::ui::Button(QStringLiteral("AI 对抗精修"), QStringLiteral("transferAdversarialRefineBtn"),
                                                       quesail::ui::QuickActionIcon::Repair, toolbarCard);
    aiPreConvertButton_ = new quesail::ui::Button(QStringLiteral("AI 预转换需人工对象"), QStringLiteral("transferAiPreConvertBtn"),
                                                  quesail::ui::QuickActionIcon::Repair, toolbarCard);
    testCompileButton_ = new quesail::ui::Button(QStringLiteral("在目标库执行测试"), QStringLiteral("transferTestCompile"),
                                                 quesail::ui::QuickActionIcon::Run, toolbarCard);
    toggleAiPanelButton_ = new quesail::ui::Button(QStringLiteral("折叠 AI 面板"), QStringLiteral("transferToggleAiPanel"),
                                                   quesail::ui::QuickActionIcon::Fold, toolbarCard);

    tbLayout->addWidget(previewDialectBadge_);
    tbLayout->addWidget(previewStatusBadge_);
    tbLayout->addStretch();
    tbLayout->addWidget(saveDdlEditButton_);
    tbLayout->addWidget(applyDegradedButton_);
    tbLayout->addWidget(revertDdlButton_);
    tbLayout->addWidget(copyDdlButton_);
    tbLayout->addWidget(copyPreviewDiagnosticButton_);
    tbLayout->addWidget(aiSuggestButton_);
    tbLayout->addWidget(adversarialRefineButton_);
    tbLayout->addWidget(aiPreConvertButton_);
    tbLayout->addWidget(testCompileButton_);
    tbLayout->addWidget(toggleAiPanelButton_);
    rightLayout->addWidget(toolbarCard);

    previewNotesView_ = new QPlainTextEdit(rightPane);
    previewNotesView_->setObjectName(QStringLiteral("transferPreviewNotesView"));
    previewNotesView_->setReadOnly(true);
    previewNotesView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    previewNotesView_->setMaximumHeight(58);
    previewNotesView_->setFrameShape(QFrame::StyledPanel);
    previewNotesView_->hide();
    rightLayout->addWidget(previewNotesView_);

    auto *rightVSplitter = new QSplitter(Qt::Vertical, rightPane);
    rightVSplitter->setChildrenCollapsible(false);

    auto *tabsCard = new QFrame(rightVSplitter);
    quesail::ui::styleCardPanel(tabsCard);
    auto *tabsLayout = new QVBoxLayout(tabsCard);
    tabsLayout->setContentsMargins(6, 6, 6, 6);
    previewRightTabs_ = new QTabWidget(tabsCard);
    previewRightTabs_->setObjectName(QStringLiteral("transferPreviewTabs"));

    // Tab 0: Dual SqlEditor DDL Diff
    auto *diffTab = new QWidget(previewRightTabs_);
    auto *diffLayout = new QHBoxLayout(diffTab);
    diffLayout->setContentsMargins(0, 4, 0, 0);
    auto *diffSplitter = new QSplitter(Qt::Horizontal, diffTab);
    diffSplitter->setChildrenCollapsible(false);

    auto *srcDdlBox = new QWidget(diffSplitter);
    auto *srcDdlLayout = new QVBoxLayout(srcDdlBox);
    srcDdlLayout->setContentsMargins(0, 0, 4, 0);
    srcDdlLayout->setSpacing(4);
    auto *srcHeader = new QLabel(QStringLiteral("源库 DDL (只读)"), srcDdlBox);
    srcHeader->setStyleSheet(QStringLiteral("font-weight:600;"));
    sourceDdlEditor_ = new SqlEditor(srcDdlBox, this);
    sourceDdlEditor_->setObjectName(QStringLiteral("transferSourceDdlEditor"));
    sourceDdlEditor_->setReadOnly(true);
    sourceDdlEditor_->setSqlToolsEnabled(false, false);
    srcDdlLayout->addWidget(srcHeader);
    srcDdlLayout->addWidget(sourceDdlEditor_, 1);

    auto *dstDdlBox = new QWidget(diffSplitter);
    auto *dstDdlLayout = new QVBoxLayout(dstDdlBox);
    dstDdlLayout->setContentsMargins(4, 0, 0, 0);
    dstDdlLayout->setSpacing(4);
    auto *dstHeader = new QLabel(QStringLiteral("目标库 DDL (可在线编辑)"), dstDdlBox);
    dstHeader->setStyleSheet(QStringLiteral("font-weight:600;"));
    targetDdlEditor_ = new SqlEditor(dstDdlBox, this);
    targetDdlEditor_->setObjectName(QStringLiteral("transferTargetDdlEditor"));
    targetDdlEditor_->setReadOnly(false);
    targetDdlEditor_->setSqlToolsEnabled(false, false);
    dstDdlLayout->addWidget(dstHeader);
    dstDdlLayout->addWidget(targetDdlEditor_, 1);

    diffSplitter->setStretchFactor(0, 1);
    diffSplitter->setStretchFactor(1, 1);
    diffLayout->addWidget(diffSplitter, 1);
    previewRightTabs_->addTab(diffTab, QStringLiteral("DDL 差异对比"));

    // Tab 1: Data SELECT / INSERT Preview
    auto *sqlTab = new QWidget(previewRightTabs_);
    auto *sqlLayout = new QVBoxLayout(sqlTab);
    sqlLayout->setContentsMargins(0, 4, 0, 0);
    auto *sqlSplitter = new QSplitter(Qt::Vertical, sqlTab);

    auto *selBox = new QWidget(sqlSplitter);
    auto *selLayout = new QVBoxLayout(selBox);
    selLayout->setContentsMargins(0, 0, 0, 4);
    selLayout->setSpacing(4);
    selLayout->addWidget(new QLabel(QStringLiteral("源库抽取 SELECT SQL"), selBox));
    previewSelectEditor_ = new SqlEditor(selBox, this);
    previewSelectEditor_->setObjectName(QStringLiteral("transferPreviewSelectEditor"));
    previewSelectEditor_->setReadOnly(true);
    previewSelectEditor_->setSqlToolsEnabled(false, false);
    selLayout->addWidget(previewSelectEditor_, 1);

    auto *insBox = new QWidget(sqlSplitter);
    auto *insLayout = new QVBoxLayout(insBox);
    insLayout->setContentsMargins(0, 4, 0, 0);
    insLayout->setSpacing(4);
    insLayout->addWidget(new QLabel(QStringLiteral("目标库写入 INSERT / UPSERT SQL"), insBox));
    previewInsertEditor_ = new SqlEditor(insBox, this);
    previewInsertEditor_->setObjectName(QStringLiteral("transferPreviewInsertEditor"));
    previewInsertEditor_->setReadOnly(true);
    previewInsertEditor_->setSqlToolsEnabled(false, false);
    insLayout->addWidget(previewInsertEditor_, 1);

    sqlLayout->addWidget(sqlSplitter, 1);
    previewRightTabs_->addTab(sqlTab, QStringLiteral("数据 SQL 预览"));

    // Tab 2: Column Mapping
    auto *mappingTab = new QWidget(previewRightTabs_);
    auto *mappingLayout = new QVBoxLayout(mappingTab);
    mappingLayout->setContentsMargins(0, 6, 0, 0);
    mappingLayout->setSpacing(6);

    auto *mappingSearchInput = new quesail::ui::TextInput(mappingTab);
    mappingSearchInput->setObjectName(QStringLiteral("transferMappingSearchInput"));
    mappingSearchInput->setPlaceholderText(QStringLiteral("按源字段名、目标字段名或类型筛选"));
    mappingSearchInput->setClearButtonEnabled(true);
    mappingLayout->addWidget(mappingSearchInput);

    mappingModel_ = new ColumnMappingModel(this);
    auto *mappingProxy = new QSortFilterProxyModel(this);
    mappingProxy->setSourceModel(mappingModel_);
    mappingProxy->setFilterKeyColumn(-1);
    mappingProxy->setFilterCaseSensitivity(Qt::CaseInsensitive);

    mappingTableView_ = new QTableView(mappingTab);
    mappingTableView_->setObjectName(QStringLiteral("transferMappingTable"));
    mappingTableView_->setModel(mappingProxy);
    mappingTableView_->setAlternatingRowColors(true);
    mappingTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    mappingTableView_->verticalHeader()->setVisible(false);
    mappingTableView_->horizontalHeader()->setStretchLastSection(true);
    mappingLayout->addWidget(mappingTableView_, 1);
    previewRightTabs_->addTab(mappingTab, QStringLiteral("字段类型映射"));

    connect(mappingSearchInput, &QLineEdit::textChanged, mappingProxy, &QSortFilterProxyModel::setFilterFixedString);

    // Tab 3: S4/S6 Split DDL Preview
    splitDdlEditor_ = new SqlEditor(previewRightTabs_, this);
    splitDdlEditor_->setObjectName(QStringLiteral("transferSplitDdlEditor"));
    splitDdlEditor_->setReadOnly(true);
    splitDdlEditor_->setSqlToolsEnabled(false, false);
    previewRightTabs_->addTab(splitDdlEditor_, QStringLiteral("S4/S6 拆分 DDL"));

    tabsLayout->addWidget(previewRightTabs_, 1);

    // Collapsible AI Panel
    aiPanel_ = new QFrame(rightVSplitter);
    aiPanel_->setObjectName(QStringLiteral("transferAiPanel"));
    quesail::ui::styleCardPanel(aiPanel_);
    auto *aiLayout = new QVBoxLayout(aiPanel_);
    aiLayout->setContentsMargins(10, 8, 10, 8);
    aiLayout->setSpacing(6);

    auto *aiHeader = new QHBoxLayout;
    aiHeader->setSpacing(8);
    auto *aiTitle = new QLabel(QStringLiteral("AI 方言转换与编译自修复"), aiPanel_);
    aiTitle->setStyleSheet(QStringLiteral("font-weight:600;"));
    aiConfidenceBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("置信度：-"), QStringLiteral("neutral"), aiPanel_);
    aiConfidenceBadge_->setObjectName(QStringLiteral("transferAiConfidenceBadge"));
    aiAutoRetryCheck_ = new quesail::ui::CheckBox(QStringLiteral("编译失败自动 AI 修复"), aiPanel_);
    aiAutoRetryCheck_->setObjectName(QStringLiteral("transferAiAutoRetry"));
    aiAutoRetryCheck_->setChecked(true);
    aiMaxRoundsInput_ = new quesail::ui::NumberInput(aiPanel_);
    aiMaxRoundsInput_->setObjectName(QStringLiteral("transferAiMaxRounds"));
    aiMaxRoundsInput_->setRange(1, 5);
    aiMaxRoundsInput_->setValue(2);
    aiMaxRoundsInput_->setSuffix(QStringLiteral(" 轮"));

    applyAiChangesButton_ = new quesail::ui::Button(QStringLiteral("应用勾选变更"), QStringLiteral("transferApplyAiChanges"),
                                                    quesail::ui::QuickActionIcon::Check, aiPanel_);
    copyAiSqlButton_ = new quesail::ui::Button(QStringLiteral("复制 AI SQL"), QStringLiteral("transferCopyAiSql"),
                                               quesail::ui::QuickActionIcon::Copy, aiPanel_);
    exportAiSqlButton_ = new quesail::ui::Button(QStringLiteral("导出 AI SQL"), QStringLiteral("transferExportAiSql"),
                                                 quesail::ui::QuickActionIcon::Export, aiPanel_);

    aiHeader->addWidget(aiTitle);
    aiHeader->addWidget(aiConfidenceBadge_);
    aiHeader->addWidget(aiAutoRetryCheck_);
    aiHeader->addWidget(aiMaxRoundsInput_);
    aiHeader->addStretch();
    aiHeader->addWidget(applyAiChangesButton_);
    aiHeader->addWidget(copyAiSqlButton_);
    aiHeader->addWidget(exportAiSqlButton_);
    aiLayout->addLayout(aiHeader);

    aiRisksLabel_ = new QLabel(defaultAiRisksPrompt(), aiPanel_);
    aiRisksLabel_->setObjectName(QStringLiteral("transferAiRisksLabel"));
    aiRisksLabel_->setWordWrap(true);
    aiLayout->addWidget(aiRisksLabel_);

    aiChangesModel_ = new AiChangesModel(this);
    aiChangesModel_->setChanges(&currentAiSuggestion_.changes);
    aiChangesTableView_ = new QTableView(aiPanel_);
    aiChangesTableView_->setObjectName(QStringLiteral("transferAiChangesTable"));
    aiChangesTableView_->setModel(aiChangesModel_);
    aiChangesTableView_->setAlternatingRowColors(true);
    aiChangesTableView_->verticalHeader()->setVisible(false);
    aiChangesTableView_->horizontalHeader()->setStretchLastSection(true);
    aiChangesTableView_->setMinimumHeight(100);
    aiChangesTableView_->setColumnWidth(0, 48);
    aiChangesTableView_->setColumnWidth(1, 200);
    aiChangesTableView_->setColumnWidth(2, 200);
    aiLayout->addWidget(aiChangesTableView_, 1);

    rightVSplitter->setStretchFactor(0, 3);
    rightVSplitter->setStretchFactor(1, 2);
    rightLayout->addWidget(rightVSplitter, 1);

    mainSplitter->setStretchFactor(0, 1);
    mainSplitter->setStretchFactor(1, 3);
    layout->addWidget(mainSplitter, 1);

    // Bottom Bar
    auto *bottomRow = new QHBoxLayout;
    bottomRow->setSpacing(8);
    auto *backBtn = new quesail::ui::Button(QStringLiteral("上一步"), QStringLiteral("transferPage3Back"),
                                            quesail::ui::QuickActionIcon::Previous, page);
    exportAllSqlButton_ = new quesail::ui::Button(QStringLiteral("导出全部 SQL 脚本"), QStringLiteral("transferExportAllSql"),
                                                  quesail::ui::QuickActionIcon::Export, page);
    toExecuteButton_ = new quesail::ui::PushButton(QStringLiteral("下一步：执行迁移"), page);
    toExecuteButton_->setObjectName(QStringLiteral("transferToExecute"));
    toExecuteButton_->setProperty("primary", true);

    bottomRow->addWidget(backBtn);
    bottomRow->addStretch();
    bottomRow->addWidget(exportAllSqlButton_);
    bottomRow->addWidget(toExecuteButton_);
    layout->addLayout(bottomRow);

    pageStack_->addWidget(page);

    // Signals for Page 3
    connect(previewFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshPreviewObjectList(); });
    connect(previewObjectListView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &current, const QModelIndex &) {
        activePreviewObjectKey_ = current.isValid()
                                      ? previewObjectModel_->entryKeyAtVisibleRow(current.row())
                                      : QString{};
        refreshSqlAndDiffPreview();
        updateActionStates();
    });
    connect(targetDdlEditor_, &QPlainTextEdit::textChanged, this, &DataTransferPane::onTargetDdlEdited);
    connect(mappingModel_, &QAbstractItemModel::dataChanged, this, [this] {
        refreshSqlAndDiffPreview();
    });
    connect(saveDdlEditButton_, &QToolButton::clicked, this, &DataTransferPane::saveManualDdlEdit);
    connect(applyDegradedButton_, &QToolButton::clicked, this, &DataTransferPane::applyDegradedPlan);
    connect(revertDdlButton_, &QToolButton::clicked, this, &DataTransferPane::revertDdlEdit);
    connect(copyDdlButton_, &QToolButton::clicked, this, &DataTransferPane::copyTargetDdl);
    connect(copyPreviewDiagnosticButton_, &QToolButton::clicked, this, &DataTransferPane::copyPreviewDiagnosticBundle);
    connect(aiSuggestButton_, &QToolButton::clicked, this, [this] {
        requestAiSuggestion(false, {}, {}, 0);
    });
    connect(adversarialRefineButton_, &QToolButton::clicked, this, &DataTransferPane::runAdversarialRefineForActiveObjectAsync);
    connect(aiPreConvertButton_, &QToolButton::clicked, this, &DataTransferPane::runAiPreConvertManualObjectsAsync);
    connect(testCompileButton_, &QToolButton::clicked, this, [this] {
        testExecuteTargetObjectDdl();
    });
    connect(toggleAiPanelButton_, &QToolButton::clicked, this, [this] {
        const bool show = !aiPanel_->isVisible();
        aiPanel_->setVisible(show);
        toggleAiPanelButton_->setText(show ? QStringLiteral("折叠 AI 面板") : QStringLiteral("展开 AI 面板"));
    });
    connect(applyAiChangesButton_, &QToolButton::clicked, this, &DataTransferPane::applyAcceptedAiChanges);
    connect(copyAiSqlButton_, &QToolButton::clicked, this, &DataTransferPane::copyAiSuggestionSql);
    connect(exportAiSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportAiSuggestionSql);
    connect(exportAllSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportAllObjectsSql);
    connect(backBtn, &QToolButton::clicked, this, [this] { setCurrentPageIndex(PageObjectsPolicy); });
    connect(toExecuteButton_, &QPushButton::clicked, this, [this] { setCurrentPageIndex(PageExecutionMonitor); });
}

void DataTransferPane::buildPageExecutionMonitor() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageExecution"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Execution & Throttling Options Card
    auto *optsCard = new QFrame(page);
    quesail::ui::styleCardPanel(optsCard);
    auto *optsGrid = new QGridLayout(optsCard);
    optsGrid->setContentsMargins(12, 10, 12, 10);
    optsGrid->setHorizontalSpacing(12);
    optsGrid->setVerticalSpacing(8);

    batchSizeInput_ = new quesail::ui::NumberInput(optsCard);
    batchSizeInput_->setObjectName(QStringLiteral("transferBatchSize"));
    batchSizeInput_->setRange(100, 50000);
    batchSizeInput_->setSingleStep(500);
    batchSizeInput_->setValue(5000);
    batchSizeInput_->setSuffix(QStringLiteral(" 行/批"));

    chunkTxCheck_ = new quesail::ui::CheckBox(QStringLiteral("每批次独立事务"), optsCard);
    chunkTxCheck_->setObjectName(QStringLiteral("transferChunkTx"));
    chunkTxCheck_->setChecked(true);

    continueOnErrorCheck_ = new quesail::ui::CheckBox(QStringLiteral("单对象失败时继续其余迁移"), optsCard);
    continueOnErrorCheck_->setObjectName(QStringLiteral("transferContinueOnError"));
    continueOnErrorCheck_->setChecked(true);

    rateRowsInput_ = new quesail::ui::NumberInput(optsCard);
    rateRowsInput_->setObjectName(QStringLiteral("transferRateRows"));
    rateRowsInput_->setRange(0, 1000000);
    rateRowsInput_->setSingleStep(1000);
    rateRowsInput_->setValue(0);
    rateRowsInput_->setSpecialValueText(QStringLiteral("不限速"));
    rateRowsInput_->setSuffix(QStringLiteral(" 行/秒"));

    rateMbInput_ = new quesail::ui::NumberInput(optsCard);
    rateMbInput_->setObjectName(QStringLiteral("transferRateMb"));
    rateMbInput_->setRange(0, 2048);
    rateMbInput_->setValue(0);
    rateMbInput_->setSpecialValueText(QStringLiteral("不限速"));
    rateMbInput_->setSuffix(QStringLiteral(" MB/秒"));

    sampleVerifyRowsInput_ = new quesail::ui::NumberInput(optsCard);
    sampleVerifyRowsInput_->setObjectName(QStringLiteral("transferSampleVerifyRows"));
    sampleVerifyRowsInput_->setRange(0, 500);
    sampleVerifyRowsInput_->setValue(20);
    sampleVerifyRowsInput_->setSuffix(QStringLiteral(" 行/表"));

    workerThreadsInput_ = new quesail::ui::NumberInput(optsCard);
    workerThreadsInput_->setObjectName(QStringLiteral("transferWorkerThreads"));
    workerThreadsInput_->setRange(1, 16);
    workerThreadsInput_->setValue(4);
    workerThreadsInput_->setSuffix(QStringLiteral(" 线程"));

    webhookUrlInput_ = new quesail::ui::TextInput(optsCard);
    webhookUrlInput_->setObjectName(QStringLiteral("transferWebhookUrl"));
    webhookUrlInput_->setPlaceholderText(QStringLiteral("可选 Webhook URL (http/https)"));
    webhookUrlInput_->setClearButtonEnabled(true);

    notifyCompleteCheck_ = new quesail::ui::CheckBox(QStringLiteral("完成时通知"), optsCard);
    notifyCompleteCheck_->setObjectName(QStringLiteral("transferNotifyComplete"));
    notifyFailureCheck_ = new quesail::ui::CheckBox(QStringLiteral("失败时通知"), optsCard);
    notifyFailureCheck_->setObjectName(QStringLiteral("transferNotifyFailure"));
    notifyPauseCheck_ = new quesail::ui::CheckBox(QStringLiteral("暂停时通知"), optsCard);
    notifyPauseCheck_->setObjectName(QStringLiteral("transferNotifyPause"));

    optsGrid->addWidget(new QLabel(QStringLiteral("批量大小"), optsCard), 0, 0);
    optsGrid->addWidget(batchSizeInput_, 0, 1);
    optsGrid->addWidget(new QLabel(QStringLiteral("行速率限制"), optsCard), 0, 2);
    optsGrid->addWidget(rateRowsInput_, 0, 3);
    optsGrid->addWidget(new QLabel(QStringLiteral("带宽限制"), optsCard), 0, 4);
    optsGrid->addWidget(rateMbInput_, 0, 5);
    optsGrid->addWidget(new QLabel(QStringLiteral("并行线程数"), optsCard), 0, 6);
    optsGrid->addWidget(workerThreadsInput_, 0, 7);

    optsGrid->addWidget(new QLabel(QStringLiteral("抽样校验"), optsCard), 1, 0);
    optsGrid->addWidget(sampleVerifyRowsInput_, 1, 1);
    optsGrid->addWidget(chunkTxCheck_, 1, 2, 1, 3);
    optsGrid->addWidget(continueOnErrorCheck_, 1, 5, 1, 3);

    optsGrid->addWidget(new QLabel(QStringLiteral("Webhook 通知"), optsCard), 2, 0);
    optsGrid->addWidget(webhookUrlInput_, 2, 1, 1, 4);
    auto *notifyChecksRow = new QHBoxLayout;
    notifyChecksRow->setContentsMargins(0, 0, 0, 0);
    notifyChecksRow->setSpacing(8);
    notifyChecksRow->addWidget(notifyCompleteCheck_);
    notifyChecksRow->addWidget(notifyFailureCheck_);
    notifyChecksRow->addWidget(notifyPauseCheck_);
    notifyChecksRow->addStretch();
    optsGrid->addLayout(notifyChecksRow, 2, 5, 1, 3);
    layout->addWidget(optsCard);

    // 2. Progress & KPI Card
    auto *progCard = new QFrame(page);
    quesail::ui::styleCardPanel(progCard);
    auto *progLayout = new QGridLayout(progCard);
    progLayout->setContentsMargins(12, 10, 12, 10);
    progLayout->setHorizontalSpacing(10);
    progLayout->setVerticalSpacing(6);

    auto makeProgress = [&](const QString &name) {
        auto *bar = new QProgressBar(progCard);
        bar->setObjectName(name);
        bar->setRange(0, 100);
        bar->setValue(0);
        bar->setTextVisible(true);
        return bar;
    };

    auto *stepMetaRow = new QHBoxLayout;
    stepMetaRow->setSpacing(12);
    currentStepLabel_ = new QLabel(QStringLiteral("当前步骤：就绪"), progCard);
    currentStepLabel_->setObjectName(QStringLiteral("transferCurrentStepLabel"));
    currentStepLabel_->setStyleSheet(QStringLiteral("font-weight:600;"));
    kpiActiveThreadsLabel_ = new QLabel(QStringLiteral("活跃线程：0"), progCard);
    kpiActiveThreadsLabel_->setObjectName(QStringLiteral("transferKpiActiveThreads"));
    kpiElapsedEtaLabel_ = new QLabel(QStringLiteral("已耗时：0 ms / 预计剩余：未知"), progCard);
    kpiElapsedEtaLabel_->setObjectName(QStringLiteral("transferKpiElapsedEta"));
    stepMetaRow->addWidget(currentStepLabel_);
    stepMetaRow->addWidget(kpiActiveThreadsLabel_);
    stepMetaRow->addStretch();
    stepMetaRow->addWidget(kpiElapsedEtaLabel_);

    totalProgressBar_ = makeProgress(QStringLiteral("transferTotalProgress"));
    s4ProgressBar_ = makeProgress(QStringLiteral("transferS4Progress"));
    s5ProgressBar_ = makeProgress(QStringLiteral("transferS5Progress"));
    s6ProgressBar_ = makeProgress(QStringLiteral("transferS6Progress"));
    tableProgressBar_ = makeProgress(QStringLiteral("transferTableProgress"));
    viewProgressBar_ = makeProgress(QStringLiteral("transferViewProgress"));
    routineProgressBar_ = makeProgress(QStringLiteral("transferRoutineProgress"));
    otherProgressBar_ = makeProgress(QStringLiteral("transferOtherProgress"));

    progLayout->addLayout(stepMetaRow, 0, 0, 1, 2);

    auto addProgressRow = [&](int rowIdx, const QString &labelText, QProgressBar *bar) {
        auto *lbl = new QLabel(labelText, progCard);
        lbl->setMinimumWidth(145);
        progLayout->addWidget(lbl, rowIdx, 0);
        progLayout->addWidget(bar, rowIdx, 1);
    };
    addProgressRow(1, QStringLiteral("加权总进度"), totalProgressBar_);
    addProgressRow(2, QStringLiteral("S4 结构创建"), s4ProgressBar_);
    addProgressRow(3, QStringLiteral("S5 数据迁移"), s5ProgressBar_);
    addProgressRow(4, QStringLiteral("S6 索引 / 约束 / 外键"), s6ProgressBar_);
    addProgressRow(5, QStringLiteral("表与数据"), tableProgressBar_);
    addProgressRow(6, QStringLiteral("视图 / 物化视图"), viewProgressBar_);
    addProgressRow(7, QStringLiteral("函数 / 过程 / 触发器"), routineProgressBar_);
    addProgressRow(8, QStringLiteral("序列 / 类型 / 其他"), otherProgressBar_);
    progLayout->setColumnStretch(1, 1);

    auto *kpiRow = new QHBoxLayout;
    kpiRow->setSpacing(12);
    kpiRowsLabel_ = new QLabel(QStringLiteral("已迁移：0 / 0 行"), progCard);
    kpiCurrentObjLabel_ = new QLabel(QStringLiteral("当前对象：就绪"), progCard);
    kpiSpeedLabel_ = new QLabel(QStringLiteral("实时吞吐：0 行/秒 · 0.00 MB/秒"), progCard);
    liveErrorJumpButton_ = new quesail::ui::Button(QStringLiteral("查看待修复队列"),
                                                   QStringLiteral("transferLiveErrorJump"),
                                                   quesail::ui::QuickActionIcon::Info,
                                                   progCard);
    liveErrorJumpButton_->hide();

    kpiRow->addWidget(kpiRowsLabel_);
    kpiRow->addWidget(kpiCurrentObjLabel_, 1);
    kpiRow->addWidget(kpiSpeedLabel_);
    kpiRow->addWidget(liveErrorJumpButton_);
    progLayout->addLayout(kpiRow, 9, 0, 1, 2);
    layout->addWidget(progCard);

    // 3. Control Row (including Single-Table Re-migration)
    auto *ctrlRow = new QHBoxLayout;
    ctrlRow->setSpacing(8);
    auto *backBtn = new quesail::ui::Button(QStringLiteral("上一步"), QStringLiteral("transferPage4Back"),
                                            quesail::ui::QuickActionIcon::Previous, page);

    remigrateTableSelect_ = new quesail::ui::Select(page);
    remigrateTableSelect_->setObjectName(QStringLiteral("transferRemigrateTableSelect"));
    remigrateTableSelect_->setProperty("elideCurrentText", true);
    remigrateTableSelect_->setMinimumWidth(170);

    remigrateTableButton_ = new quesail::ui::Button(QStringLiteral("单表重迁"),
                                                    QStringLiteral("transferRemigrateTableBtn"),
                                                    quesail::ui::QuickActionIcon::Refresh,
                                                    page);

    runMigrationButton_ = new quesail::ui::PushButton(QStringLiteral("开始迁移"), page);
    runMigrationButton_->setObjectName(QStringLiteral("transferRunMigration"));
    runMigrationButton_->setProperty("primary", true);

    pauseMigrationButton_ = new quesail::ui::Button(QStringLiteral("暂停"), QStringLiteral("transferPauseMigration"),
                                                    quesail::ui::QuickActionIcon::Pause, page);
    resumeMigrationButton_ = new quesail::ui::Button(QStringLiteral("继续"), QStringLiteral("transferResumeMigration"),
                                                     quesail::ui::QuickActionIcon::Run, page);
    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("transferStopMigration"),
                                          quesail::ui::QuickActionIcon::Stop, page);
    toggleLogButton_ = new quesail::ui::Button(QStringLiteral("查看执行日志"), QStringLiteral("transferToggleLog"),
                                               quesail::ui::QuickActionIcon::Outline, page);

    ctrlRow->addWidget(backBtn);
    ctrlRow->addWidget(remigrateTableSelect_);
    ctrlRow->addWidget(remigrateTableButton_);
    ctrlRow->addStretch();
    ctrlRow->addWidget(toggleLogButton_);
    ctrlRow->addWidget(pauseMigrationButton_);
    ctrlRow->addWidget(resumeMigrationButton_);
    ctrlRow->addWidget(stopButton_);
    ctrlRow->addWidget(runMigrationButton_);
    layout->addLayout(ctrlRow);

    // 4. Live All-Objects Progress & Filtered Execution Log Tabs
    auto *bottomCard = new QFrame(page);
    quesail::ui::styleCardPanel(bottomCard);
    auto *bottomLayout = new QVBoxLayout(bottomCard);
    bottomLayout->setContentsMargins(8, 8, 8, 8);
    bottomLayout->setSpacing(6);

    execBottomTabs_ = new QTabWidget(bottomCard);
    execBottomTabs_->setObjectName(QStringLiteral("transferExecBottomTabs"));

    // Tab 0 (Default): All Objects Live Progress
    auto *liveTab = new QWidget(execBottomTabs_);
    auto *liveLayout = new QVBoxLayout(liveTab);
    liveLayout->setContentsMargins(0, 6, 0, 0);
    liveLayout->setSpacing(6);

    auto *liveFilterRow = new QHBoxLayout;
    liveFilterRow->setSpacing(6);
    liveStatusFilter_ = new quesail::ui::Select(liveTab);
    liveStatusFilter_->setObjectName(QStringLiteral("transferLiveStatusFilter"));
    liveStatusFilter_->addItem(QStringLiteral("全部"), QStringLiteral(""));
    liveStatusFilter_->addItem(QStringLiteral("待处理"), QStringLiteral("pending"));
    liveStatusFilter_->addItem(QStringLiteral("迁移中"), QStringLiteral("running"));
    liveStatusFilter_->addItem(QStringLiteral("成功"), QStringLiteral("success"));
    liveStatusFilter_->addItem(QStringLiteral("警告"), QStringLiteral("warning"));
    liveStatusFilter_->addItem(QStringLiteral("失败"), QStringLiteral("failed"));
    liveStatusFilter_->addItem(QStringLiteral("跳过"), QStringLiteral("skipped"));

    liveSearchInput_ = new quesail::ui::TextInput(liveTab);
    liveSearchInput_->setObjectName(QStringLiteral("transferLiveSearch"));
    liveSearchInput_->setPlaceholderText(QStringLiteral("按 Schema、对象名或说明搜索"));
    liveSearchInput_->setClearButtonEnabled(true);

    liveFilterRow->addWidget(new QLabel(QStringLiteral("状态筛选"), liveTab));
    liveFilterRow->addWidget(liveStatusFilter_);
    liveFilterRow->addWidget(liveSearchInput_, 1);
    liveLayout->addLayout(liveFilterRow);

    liveObjectModel_ = new ReportObjectModel(this);
    liveObjectTableView_ = new QTableView(liveTab);
    liveObjectTableView_->setObjectName(QStringLiteral("transferLiveObjectTable"));
    liveObjectTableView_->setModel(liveObjectModel_);
    liveObjectTableView_->setAlternatingRowColors(true);
    liveObjectTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    liveObjectTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    liveObjectTableView_->verticalHeader()->setVisible(false);
    liveObjectTableView_->horizontalHeader()->setStretchLastSection(true);
    liveLayout->addWidget(liveObjectTableView_, 1);
    execBottomTabs_->addTab(liveTab, QStringLiteral("全部对象处理进度"));

    // Tab 1: Filtered Execution Log
    auto *logTab = new QWidget(execBottomTabs_);
    auto *logLayout = new QVBoxLayout(logTab);
    logLayout->setContentsMargins(0, 6, 0, 0);
    logLayout->setSpacing(6);

    auto *logFilterRow = new QHBoxLayout;
    logFilterRow->setSpacing(6);
    logStepFilter_ = new quesail::ui::Select(logTab);
    logStepFilter_->setObjectName(QStringLiteral("transferLogStepFilter"));
    logStepFilter_->addItem(QStringLiteral("全部步骤"), QStringLiteral("ALL"));
    for (int s = 1; s <= 8; ++s) {
        const QString code = QStringLiteral("S%1").arg(s);
        logStepFilter_->addItem(code, code);
    }

    logLevelFilter_ = new quesail::ui::Select(logTab);
    logLevelFilter_->setObjectName(QStringLiteral("transferLogLevelFilter"));
    logLevelFilter_->addItem(QStringLiteral("全部级别"), QStringLiteral("ALL"));
    logLevelFilter_->addItem(QStringLiteral("INFO"), QStringLiteral("INFO"));
    logLevelFilter_->addItem(QStringLiteral("WARN"), QStringLiteral("WARN"));
    logLevelFilter_->addItem(QStringLiteral("ERROR"), QStringLiteral("ERROR"));

    logSearchInput_ = new quesail::ui::TextInput(logTab);
    logSearchInput_->setObjectName(QStringLiteral("transferLogSearch"));
    logSearchInput_->setPlaceholderText(QStringLiteral("按对象名或日志内容筛选"));
    logSearchInput_->setClearButtonEnabled(true);

    logFilterRow->addWidget(logStepFilter_);
    logFilterRow->addWidget(logLevelFilter_);
    logFilterRow->addWidget(logSearchInput_, 1);
    logLayout->addLayout(logFilterRow);

    execLogView_ = new QPlainTextEdit(logTab);
    execLogView_->setObjectName(QStringLiteral("transferExecLog"));
    execLogView_->setReadOnly(true);
    execLogView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    execLogView_->setMaximumBlockCount(kMaxLogLines);
    execLogView_->setPlaceholderText(QStringLiteral("迁移任务执行日志将实时输出在此处"));
    logLayout->addWidget(execLogView_, 1);
    execBottomTabs_->addTab(logTab, QStringLiteral("执行日志"));
    execBottomTabs_->setCurrentIndex(0);

    bottomLayout->addWidget(execBottomTabs_, 1);
    layout->addWidget(bottomCard, 1);

    pageStack_->addWidget(page);

    // Signals for Page 4
    connect(runMigrationButton_, &QPushButton::clicked, this, [this] { startMigration(false); });
    connect(remigrateTableButton_, &QToolButton::clicked, this, &DataTransferPane::remigrateSelectedTable);
    connect(pauseMigrationButton_, &QToolButton::clicked, this, &DataTransferPane::pauseMigration);
    connect(resumeMigrationButton_, &QToolButton::clicked, this, &DataTransferPane::resumeMigration);
    connect(stopButton_, &QToolButton::clicked, this, &DataTransferPane::stopOperation);
    connect(toggleLogButton_, &QToolButton::clicked, this, [this] {
        if (!execBottomTabs_)
            return;
        execBottomTabs_->setCurrentIndex(execBottomTabs_->currentIndex() == 1 ? 0 : 1);
    });
    connect(execBottomTabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        toggleLogButton_->setText(idx == 1 ? QStringLiteral("返回对象进度") : QStringLiteral("查看执行日志"));
    });
    connect(liveStatusFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyLiveObjectFilters(); });
    connect(liveSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { applyLiveObjectFilters(); });
    connect(logStepFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshFilteredLogs(); });
    connect(logLevelFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { refreshFilteredLogs(); });
    connect(logSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { refreshFilteredLogs(); });
    connect(liveErrorJumpButton_, &QToolButton::clicked, this, [this] {
        setCurrentPageIndex(PageResultPending);
        resultSubTabs_->setCurrentIndex(1);
    });
    connect(backBtn, &QToolButton::clicked, this, [this] { setCurrentPageIndex(PageSqlPreviewAi); });
}

void DataTransferPane::buildPageResultPending() {
    auto *page = new QWidget(pageStack_);
    page->setObjectName(QStringLiteral("transferPageResultPending"));
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 1. Summary Badges Row & Step/Error Distribution Strips
    auto *summaryCard = new QFrame(page);
    quesail::ui::styleCardPanel(summaryCard);
    auto *summaryOuter = new QVBoxLayout(summaryCard);
    summaryOuter->setContentsMargins(12, 8, 12, 8);
    summaryOuter->setSpacing(6);

    auto *sumRow = new QHBoxLayout;
    sumRow->setSpacing(8);

    sumSuccessBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("成功 0"), QStringLiteral("success"), summaryCard);
    sumFailedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("失败 0"), QStringLiteral("danger"), summaryCard);
    sumWarningBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("警告 0"), QStringLiteral("warning"), summaryCard);
    sumSkippedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("跳过 0"), QStringLiteral("neutral"), summaryCard);
    sumRowsBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("已迁移 0 行"), QStringLiteral("dev"), summaryCard);
    sumElapsedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("耗时 0 ms"), QStringLiteral("neutral"), summaryCard);
    sumStorageBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("目标空间 -"), QStringLiteral("neutral"), summaryCard);
    openSummaryReportButton_ = new quesail::ui::Button(QStringLiteral("查看详细报告"),
                                                       QStringLiteral("transferOpenSummaryReportBtn"),
                                                       quesail::ui::QuickActionIcon::Bi,
                                                       summaryCard);

    sumRow->addWidget(sumSuccessBadge_);
    sumRow->addWidget(sumFailedBadge_);
    sumRow->addWidget(sumWarningBadge_);
    sumRow->addWidget(sumSkippedBadge_);
    sumRow->addWidget(sumRowsBadge_);
    sumRow->addWidget(sumElapsedBadge_);
    sumRow->addWidget(sumStorageBadge_);
    sumRow->addStretch();
    sumRow->addWidget(openSummaryReportButton_);
    summaryOuter->addLayout(sumRow);

    stepElapsedStrip_ = new QWidget(summaryCard);
    stepElapsedStrip_->setObjectName(QStringLiteral("transferStepElapsedStrip"));
    stepElapsedLayout_ = new QHBoxLayout(stepElapsedStrip_);
    stepElapsedLayout_->setContentsMargins(0, 0, 0, 0);
    stepElapsedLayout_->setSpacing(6);
    stepElapsedStrip_->hide();
    summaryOuter->addWidget(stepElapsedStrip_);

    errorCategoryStrip_ = new QWidget(summaryCard);
    errorCategoryStrip_->setObjectName(QStringLiteral("transferErrorCategoryStrip"));
    errorCategoryLayout_ = new QHBoxLayout(errorCategoryStrip_);
    errorCategoryLayout_->setContentsMargins(0, 0, 0, 0);
    errorCategoryLayout_->setSpacing(6);
    errorCategoryStrip_->hide();
    summaryOuter->addWidget(errorCategoryStrip_);

    layout->addWidget(summaryCard);

    // 2. Result Sub-Tabs
    auto *tabsCard = new QFrame(page);
    quesail::ui::styleCardPanel(tabsCard);
    auto *tabsLayout = new QVBoxLayout(tabsCard);
    tabsLayout->setContentsMargins(8, 8, 8, 8);
    resultSubTabs_ = new QTabWidget(tabsCard);
    resultSubTabs_->setObjectName(QStringLiteral("transferResultSubTabs"));

    // Sub-tab 0 (Default): All Objects Overview
    auto *reportTab = new QWidget(resultSubTabs_);
    auto *reportLayout = new QVBoxLayout(reportTab);
    reportLayout->setContentsMargins(0, 6, 0, 0);
    reportLayout->setSpacing(6);

    auto *reportFilterRow = new QHBoxLayout;
    reportFilterRow->setSpacing(6);
    reportKindFilter_ = new quesail::ui::Select(reportTab);
    reportKindFilter_->addItem(QStringLiteral("全部对象类型"), QStringLiteral(""));
    for (int k = static_cast<int>(quesail::MigrationObjectKind::Table);
         k <= static_cast<int>(quesail::MigrationObjectKind::ForeignKey); ++k) {
        const auto kindVal = static_cast<quesail::MigrationObjectKind>(k);
        reportKindFilter_->addItem(quesail::migrationObjectKindLabel(kindVal),
                                   quesail::migrationObjectKindKey(kindVal));
    }

    reportStatusFilter_ = new quesail::ui::Select(reportTab);
    reportStatusFilter_->addItem(QStringLiteral("全部状态"), QStringLiteral(""));
    reportStatusFilter_->addItem(QStringLiteral("成功"), QStringLiteral("success"));
    reportStatusFilter_->addItem(QStringLiteral("警告"), QStringLiteral("warning"));
    reportStatusFilter_->addItem(QStringLiteral("失败"), QStringLiteral("failed"));
    reportStatusFilter_->addItem(QStringLiteral("跳过"), QStringLiteral("skipped"));
    reportStatusFilter_->addItem(QStringLiteral("已解决"), QStringLiteral("resolved"));
    reportStatusFilter_->addItem(QStringLiteral("等待执行"), QStringLiteral("pending"));
    reportStatusFilter_->addItem(QStringLiteral("已暂停"), QStringLiteral("paused"));
    reportStatusFilter_->addItem(QStringLiteral("已取消"), QStringLiteral("cancelled"));

    reportSearchInput_ = new quesail::ui::TextInput(reportTab);
    reportSearchInput_->setPlaceholderText(QStringLiteral("搜索源对象、目标对象或备注"));
    reportSearchInput_->setClearButtonEnabled(true);

    reportJumpErrorButton_ = new quesail::ui::Button(QStringLiteral("查看与处理详情"),
                                                     QStringLiteral("transferReportJumpError"),
                                                     quesail::ui::QuickActionIcon::Repair, reportTab);
    reportResolveWarningButton_ = new quesail::ui::Button(QStringLiteral("确认告警已处理"),
                                                          QStringLiteral("transferReportResolveWarning"),
                                                          quesail::ui::QuickActionIcon::Check, reportTab);
    copyReportDiagnosticButton_ = new quesail::ui::Button(QStringLiteral("复制 DDL 与原因"),
                                                          QStringLiteral("transferCopyReportDiagnostic"),
                                                          quesail::ui::QuickActionIcon::Copy, reportTab);
    exportReportSingleErrorButton_ = new quesail::ui::Button(QStringLiteral("导出当前失败"),
                                                             QStringLiteral("transferExportReportSingleError"),
                                                             quesail::ui::QuickActionIcon::Export, reportTab);
    generateAiReportButton_ = new quesail::ui::Button(QStringLiteral("生成 AI 报告总结"),
                                                      QStringLiteral("transferGenerateAiReportSummary"),
                                                      quesail::ui::QuickActionIcon::Message, reportTab);
    exportReportPdfButton_ = new quesail::ui::Button(QStringLiteral("导出迁移报告 PDF"),
                                                     QStringLiteral("transferExportReportPdf"),
                                                     quesail::ui::QuickActionIcon::Export, reportTab);
    exportReportDocxButton_ = new quesail::ui::Button(QStringLiteral("导出迁移报告 Word"),
                                                      QStringLiteral("transferExportReportDocx"),
                                                      quesail::ui::QuickActionIcon::Export, reportTab);
    exportReportCsvButton_ = new quesail::ui::Button(QStringLiteral("导出明细 CSV"),
                                                     QStringLiteral("transferExportReportCsv"),
                                                     quesail::ui::QuickActionIcon::Export, reportTab);

    reportFilterRow->addWidget(reportKindFilter_);
    reportFilterRow->addWidget(reportStatusFilter_);
    reportFilterRow->addWidget(reportSearchInput_, 1);
    reportFilterRow->addWidget(reportJumpErrorButton_);
    reportFilterRow->addWidget(reportResolveWarningButton_);
    reportFilterRow->addWidget(copyReportDiagnosticButton_);
    reportFilterRow->addWidget(exportReportSingleErrorButton_);
    reportFilterRow->addWidget(generateAiReportButton_);
    reportFilterRow->addWidget(exportReportPdfButton_);
    reportFilterRow->addWidget(exportReportDocxButton_);
    reportFilterRow->addWidget(exportReportCsvButton_);
    reportLayout->addLayout(reportFilterRow);

    auto *reportSplitter = new QSplitter(Qt::Vertical, reportTab);
    reportSplitter->setChildrenCollapsible(false);

    reportModel_ = new ReportObjectModel(this);
    reportTableView_ = new QTableView(reportSplitter);
    reportTableView_->setObjectName(QStringLiteral("transferReportTable"));
    reportTableView_->setModel(reportModel_);
    reportTableView_->setAlternatingRowColors(true);
    reportTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    reportTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    reportTableView_->verticalHeader()->setVisible(false);
    reportTableView_->horizontalHeader()->setStretchLastSection(true);

    reportObjectDetailView_ = new QPlainTextEdit(reportSplitter);
    reportObjectDetailView_->setObjectName(QStringLiteral("transferReportObjectDetailView"));
    reportObjectDetailView_->setReadOnly(true);
    reportObjectDetailView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    reportObjectDetailView_->setMaximumHeight(160);
    reportObjectDetailView_->setPlaceholderText(QStringLiteral("选择上方对象查看完整迁移状态、转换警告说明、源/目标 DDL 与原因（支持鼠标拖选复制）"));

    reportSplitter->setStretchFactor(0, 3);
    reportSplitter->setStretchFactor(1, 2);
    reportLayout->addWidget(reportSplitter, 1);
    resultSubTabs_->addTab(reportTab, QStringLiteral("全部对象处理情况"));

    // Sub-tab 1: Pending Error Queue
    auto *pendingTab = new QWidget(resultSubTabs_);
    auto *pendingLayout = new QVBoxLayout(pendingTab);
    pendingLayout->setContentsMargins(0, 6, 0, 0);
    pendingLayout->setSpacing(6);

    auto *pendingFilterRow = new QHBoxLayout;
    pendingFilterRow->setSpacing(6);
    pendingCategoryFilter_ = new quesail::ui::Select(pendingTab);
    pendingCategoryFilter_->addItem(QStringLiteral("全部错误分类"), -1);
    for (int c = static_cast<int>(quesail::MigrationErrorCategory::Syntax);
         c <= static_cast<int>(quesail::MigrationErrorCategory::Other); ++c) {
        const auto cat = static_cast<quesail::MigrationErrorCategory>(c);
        pendingCategoryFilter_->addItem(quesail::migrationErrorCategoryLabel(cat), c);
    }

    pendingKindFilter_ = new quesail::ui::Select(pendingTab);
    pendingKindFilter_->addItem(QStringLiteral("全部对象类型"), QStringLiteral(""));
    for (int k = static_cast<int>(quesail::MigrationObjectKind::Table);
         k <= static_cast<int>(quesail::MigrationObjectKind::ForeignKey); ++k) {
        const auto kindVal = static_cast<quesail::MigrationObjectKind>(k);
        pendingKindFilter_->addItem(quesail::migrationObjectKindLabel(kindVal),
                                    quesail::migrationObjectKindKey(kindVal));
    }

    pendingSearchInput_ = new quesail::ui::TextInput(pendingTab);
    pendingSearchInput_->setPlaceholderText(QStringLiteral("搜索对象名或错误信息"));
    pendingSearchInput_->setClearButtonEnabled(true);

    exportFailedSqlButton_ = new quesail::ui::Button(QStringLiteral("导出全部失败"),
                                                     QStringLiteral("transferExportFailedSql"),
                                                     quesail::ui::QuickActionIcon::Export, pendingTab);
    batchRetryButton_ = new quesail::ui::Button(QStringLiteral("批量重试选中"),
                                                QStringLiteral("transferBatchRetry"),
                                                quesail::ui::QuickActionIcon::Run, pendingTab);
    markResolvedButton_ = new quesail::ui::Button(QStringLiteral("标记已解决"),
                                                  QStringLiteral("transferMarkResolved"),
                                                  quesail::ui::QuickActionIcon::Check, pendingTab);

    pendingFilterRow->addWidget(pendingCategoryFilter_);
    pendingFilterRow->addWidget(pendingKindFilter_);
    pendingFilterRow->addWidget(pendingSearchInput_, 1);
    pendingFilterRow->addWidget(exportFailedSqlButton_);
    pendingFilterRow->addWidget(batchRetryButton_);
    pendingFilterRow->addWidget(markResolvedButton_);
    pendingLayout->addLayout(pendingFilterRow);

    auto *pendingSplitter = new QSplitter(Qt::Horizontal, pendingTab);
    pendingSplitter->setChildrenCollapsible(false);

    pendingErrorModel_ = new ErrorQueueModel(this);
    pendingErrorTableView_ = new QTableView(pendingSplitter);
    pendingErrorTableView_->setObjectName(QStringLiteral("transferPendingErrorTable"));
    pendingErrorTableView_->setModel(pendingErrorModel_);
    pendingErrorTableView_->setAlternatingRowColors(true);
    pendingErrorTableView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    pendingErrorTableView_->setSelectionMode(QAbstractItemView::SingleSelection);
    pendingErrorTableView_->verticalHeader()->setVisible(false);
    pendingErrorTableView_->horizontalHeader()->setStretchLastSection(true);
    pendingErrorTableView_->setColumnWidth(0, 44);

    auto *pendingRight = new QWidget(pendingSplitter);
    auto *pendingRightLayout = new QVBoxLayout(pendingRight);
    pendingRightLayout->setContentsMargins(6, 0, 0, 0);
    pendingRightLayout->setSpacing(6);

    auto *pendingRightSplitter = new QSplitter(Qt::Vertical, pendingRight);
    pendingRightSplitter->setObjectName(QStringLiteral("transferPendingVerticalSplitter"));
    pendingRightSplitter->setChildrenCollapsible(false);

    pendingRawErrorView_ = new QPlainTextEdit(pendingRightSplitter);
    pendingRawErrorView_->setObjectName(QStringLiteral("transferPendingRawErrorView"));
    pendingRawErrorView_->setReadOnly(true);
    pendingRawErrorView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    pendingRawErrorView_->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    pendingRawErrorView_->setMinimumHeight(64);
    pendingRawErrorView_->setPlaceholderText(
        QStringLiteral("选择左侧失败对象查看完整报错详情、源对象/失败 SQL 与在线修复编辑器（支持鼠标拖选复制）"));

    auto *refSqlContainer = new QWidget(pendingRightSplitter);
    auto *refSqlLayout = new QVBoxLayout(refSqlContainer);
    refSqlLayout->setContentsMargins(0, 0, 0, 0);
    refSqlLayout->setSpacing(4);
    pendingReferenceSqlTabs_ = new QTabWidget(refSqlContainer);
    pendingReferenceSqlTabs_->setObjectName(QStringLiteral("transferPendingReferenceSqlTabs"));

    pendingFailedSqlView_ = new SqlEditor(pendingReferenceSqlTabs_, this);
    pendingFailedSqlView_->setObjectName(QStringLiteral("transferPendingFailedSqlEditor"));
    pendingFailedSqlView_->setReadOnly(true);
    pendingFailedSqlView_->setSqlToolsEnabled(false, false);
    pendingReferenceSqlTabs_->addTab(pendingFailedSqlView_, QStringLiteral("失败执行 SQL"));

    pendingSourceDdlView_ = new SqlEditor(pendingReferenceSqlTabs_, this);
    pendingSourceDdlView_->setObjectName(QStringLiteral("transferPendingSourceDdlEditor"));
    pendingSourceDdlView_->setReadOnly(true);
    pendingSourceDdlView_->setSqlToolsEnabled(false, false);
    pendingReferenceSqlTabs_->addTab(pendingSourceDdlView_, QStringLiteral("源对象 DDL"));
    refSqlLayout->addWidget(pendingReferenceSqlTabs_, 1);

    auto *fixDdlContainer = new QWidget(pendingRightSplitter);
    auto *fixDdlLayout = new QVBoxLayout(fixDdlContainer);
    fixDdlLayout->setContentsMargins(0, 0, 0, 0);
    fixDdlLayout->setSpacing(4);
    fixDdlLayout->addWidget(new QLabel(QStringLiteral("修复目标 DDL (编辑后可直接保存或重试)"), fixDdlContainer));
    pendingFixDdlEditor_ = new SqlEditor(fixDdlContainer, this);
    pendingFixDdlEditor_->setObjectName(QStringLiteral("transferPendingFixDdlEditor"));
    pendingFixDdlEditor_->setSqlToolsEnabled(false, false);
    fixDdlLayout->addWidget(pendingFixDdlEditor_, 1);

    pendingRightSplitter->setStretchFactor(0, 1);
    pendingRightSplitter->setStretchFactor(1, 2);
    pendingRightSplitter->setStretchFactor(2, 3);
    pendingRightSplitter->setSizes({95, 165, 240});

    auto *pendingEditActions = new QHBoxLayout;
    pendingEditActions->setSpacing(6);
    copyPendingSqlButton_ = new quesail::ui::Button(QStringLiteral("复制失败 SQL"),
                                                    QStringLiteral("transferCopyPendingSql"),
                                                    quesail::ui::QuickActionIcon::Copy, pendingRight);
    copyPendingDiagnosticButton_ = new quesail::ui::Button(QStringLiteral("复制完整诊断"),
                                                           QStringLiteral("transferCopyPendingDiagnostic"),
                                                           quesail::ui::QuickActionIcon::Copy, pendingRight);
    exportSingleFailedSqlButton_ = new quesail::ui::Button(QStringLiteral("导出当前失败"),
                                                           QStringLiteral("transferExportSingleFailedSql"),
                                                           quesail::ui::QuickActionIcon::Export, pendingRight);
    savePendingFixButton_ = new quesail::ui::Button(QStringLiteral("保存改写 DDL"),
                                                    QStringLiteral("transferSavePendingFix"),
                                                    quesail::ui::QuickActionIcon::Save, pendingRight);
    aiFixPendingButton_ = new quesail::ui::Button(QStringLiteral("AI 修复建议"),
                                                  QStringLiteral("transferAiFixPending"),
                                                  quesail::ui::QuickActionIcon::Repair, pendingRight);
    retrySingleButton_ = new quesail::ui::Button(QStringLiteral("单对象重试"),
                                                 QStringLiteral("transferRetrySingle"),
                                                 quesail::ui::QuickActionIcon::Run, pendingRight);

    pendingEditActions->addWidget(copyPendingSqlButton_);
    pendingEditActions->addWidget(copyPendingDiagnosticButton_);
    pendingEditActions->addWidget(exportSingleFailedSqlButton_);
    pendingEditActions->addStretch();
    pendingEditActions->addWidget(savePendingFixButton_);
    pendingEditActions->addWidget(aiFixPendingButton_);
    pendingEditActions->addWidget(retrySingleButton_);

    pendingRightLayout->addWidget(pendingRightSplitter, 1);
    pendingRightLayout->addLayout(pendingEditActions);

    pendingSplitter->setStretchFactor(0, 3);
    pendingSplitter->setStretchFactor(1, 3);
    pendingLayout->addWidget(pendingSplitter, 1);
    resultSubTabs_->addTab(pendingTab, QStringLiteral("待处理错误队列"));

    // Sub-tab 2: Post-Migration Verification
    auto *verifyTab = new QWidget(resultSubTabs_);
    auto *verifyLayout = new QVBoxLayout(verifyTab);
    verifyLayout->setContentsMargins(0, 6, 0, 0);
    verifyLayout->setSpacing(6);

    auto *verifyTopRow = new QHBoxLayout;
    verifyTopRow->setSpacing(8);
    runVerifyButton_ = new quesail::ui::Button(QStringLiteral("执行迁移后校验"),
                                               QStringLiteral("transferRunVerify"),
                                               quesail::ui::QuickActionIcon::Check, verifyTab);
    aiVerifyAttributionButton_ = new quesail::ui::Button(QStringLiteral("AI 差异归因分析"),
                                                         QStringLiteral("transferAiVerifyAttribution"),
                                                         quesail::ui::QuickActionIcon::Message, verifyTab);
    jumpInvalidFixButton_ = new quesail::ui::Button(QStringLiteral("跳转至待修复队列"),
                                                    QStringLiteral("transferJumpInvalidFix"),
                                                    quesail::ui::QuickActionIcon::Locate, verifyTab);
    verifyTopRow->addWidget(runVerifyButton_);
    verifyTopRow->addWidget(aiVerifyAttributionButton_);
    verifyTopRow->addWidget(jumpInvalidFixButton_);
    verifyTopRow->addStretch();
    verifyLayout->addLayout(verifyTopRow);

    verifySubTabs_ = new QTabWidget(verifyTab);
    verifyObjectCountModel_ = new VerificationTableModel(VerificationTableModel::Mode::ObjectCounts, this);
    verifyRowCountModel_ = new VerificationTableModel(VerificationTableModel::Mode::RowCounts, this);
    verifyRoutineModel_ = new VerificationTableModel(VerificationTableModel::Mode::Routines, this);
    verifySampleModel_ = new VerificationTableModel(VerificationTableModel::Mode::SampledDiffs, this);
    verifyFkModel_ = new VerificationTableModel(VerificationTableModel::Mode::ForeignKeys, this);

    auto makeVerifyTable = [&](const QString &name, VerificationTableModel *model) {
        auto *tv = new QTableView(verifySubTabs_);
        tv->setObjectName(name);
        tv->setModel(model);
        tv->setAlternatingRowColors(true);
        tv->setSelectionBehavior(QAbstractItemView::SelectRows);
        tv->setSelectionMode(QAbstractItemView::SingleSelection);
        tv->verticalHeader()->setVisible(false);
        tv->horizontalHeader()->setStretchLastSection(true);
        return tv;
    };

    verifyObjectCountTable_ = makeVerifyTable(QStringLiteral("transferVerifyObjectCountTable"), verifyObjectCountModel_);
    verifyRowCountTable_ = makeVerifyTable(QStringLiteral("transferVerifyRowCountTable"), verifyRowCountModel_);
    verifyRoutineTable_ = makeVerifyTable(QStringLiteral("transferVerifyRoutineTable"), verifyRoutineModel_);
    verifyFkTable_ = makeVerifyTable(QStringLiteral("transferVerifyFkTable"), verifyFkModel_);

    auto *verifySampleTab = new QWidget(verifySubTabs_);
    auto *verifySampleLayout = new QVBoxLayout(verifySampleTab);
    verifySampleLayout->setContentsMargins(0, 0, 0, 0);
    verifySampleLayout->setSpacing(6);
    auto *verifySampleSplitter = new QSplitter(Qt::Vertical, verifySampleTab);
    verifySampleSplitter->setChildrenCollapsible(false);

    verifySampleTable_ = makeVerifyTable(QStringLiteral("transferVerifySampleTable"), verifySampleModel_);
    verifySampleTable_->setParent(verifySampleSplitter);
    verifySampleSplitter->addWidget(verifySampleTable_);

    auto *sampleDetailPanel = new QWidget(verifySampleSplitter);
    auto *sampleDetailLayout = new QVBoxLayout(sampleDetailPanel);
    sampleDetailLayout->setContentsMargins(4, 4, 4, 4);
    sampleDetailLayout->setSpacing(6);

    auto *sampleDetailTopRow = new QHBoxLayout;
    sampleDetailTopRow->setSpacing(6);
    auto *sampleDetailTitle = new QLabel(
        QStringLiteral("抽样差异详情（含两端字段类型、抽样 SQL 与单行核对查询 SQL，支持鼠标拖选复制）"),
        sampleDetailPanel);
    copySampleDiffButton_ = new quesail::ui::Button(QStringLiteral("复制差异详情"),
                                                    QStringLiteral("transferCopySampleDiff"),
                                                    quesail::ui::QuickActionIcon::Copy,
                                                    sampleDetailPanel);
    exportSingleSampleDiffButton_ = new quesail::ui::Button(QStringLiteral("导出当前表差异"),
                                                            QStringLiteral("transferExportSingleSampleDiff"),
                                                            quesail::ui::QuickActionIcon::Export,
                                                            sampleDetailPanel);
    exportAllSampleDiffButton_ = new quesail::ui::Button(QStringLiteral("导出全部差异"),
                                                         QStringLiteral("transferExportAllSampleDiff"),
                                                         quesail::ui::QuickActionIcon::Export,
                                                         sampleDetailPanel);
    sampleDetailTopRow->addWidget(sampleDetailTitle);
    sampleDetailTopRow->addStretch();
    sampleDetailTopRow->addWidget(copySampleDiffButton_);
    sampleDetailTopRow->addWidget(exportSingleSampleDiffButton_);
    sampleDetailTopRow->addWidget(exportAllSampleDiffButton_);

    verifySampleDetailView_ = new QPlainTextEdit(sampleDetailPanel);
    verifySampleDetailView_->setObjectName(QStringLiteral("transferVerifySampleDetail"));
    verifySampleDetailView_->setReadOnly(true);
    verifySampleDetailView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    verifySampleDetailView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    verifySampleDetailView_->setPlaceholderText(
        QStringLiteral("点击上方抽样比对表中的任意一行，即可查看完整差异数据、两端字段类型以及源库/目标库核对查询 SQL"));

    sampleDetailLayout->addLayout(sampleDetailTopRow);
    sampleDetailLayout->addWidget(verifySampleDetailView_, 1);
    verifySampleSplitter->addWidget(sampleDetailPanel);
    verifySampleSplitter->setSizes({210, 260});
    verifySampleLayout->addWidget(verifySampleSplitter, 1);

    verifySubTabs_->addTab(verifyObjectCountTable_, QStringLiteral("对象数量对比"));
    verifySubTabs_->addTab(verifyRowCountTable_, QStringLiteral("表行数校验"));
    verifySubTabs_->addTab(verifyRoutineTable_, QStringLiteral("例程编译状态"));
    verifySubTabs_->addTab(verifySampleTab, QStringLiteral("抽样数据比对"));
    verifySubTabs_->addTab(verifyFkTable_, QStringLiteral("外键完整性校验"));
    verifyLayout->addWidget(verifySubTabs_, 1);
    resultSubTabs_->addTab(verifyTab, QStringLiteral("迁移后数据校验"));

    // Sub-tab 3: Rich Visual Migration Analysis & Summary Report
    reportDashboard_ = new MigrationReportDashboard(resultSubTabs_);
    resultSubTabs_->addTab(reportDashboard_, QStringLiteral("迁移分析报告"));
    resultSubTabs_->setCurrentIndex(0);

    tabsLayout->addWidget(resultSubTabs_, 1);
    layout->addWidget(tabsCard, 1);

    pageStack_->addWidget(page);

    // Signals for Page 5
    connect(pendingCategoryFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyPendingFilters(); });
    connect(pendingKindFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyPendingFilters(); });
    connect(pendingSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { applyPendingFilters(); });
    connect(pendingErrorTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onPendingErrorSelected(); });
    connect(copyPendingSqlButton_, &QToolButton::clicked, this, [this] {
        const QString text = (pendingReferenceSqlTabs_ && pendingReferenceSqlTabs_->currentIndex() == 1 && pendingSourceDdlView_)
                                 ? pendingSourceDdlView_->textSnapshot().trimmed()
                                 : (pendingFailedSqlView_ ? pendingFailedSqlView_->textSnapshot().trimmed() : QString{});
        if (!text.isEmpty())
            QApplication::clipboard()->setText(text);
    });
    connect(copyPendingDiagnosticButton_, &QToolButton::clicked, this, &DataTransferPane::copyPendingDiagnosticBundle);
    connect(exportSingleFailedSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportSingleFailedPendingSql);
    connect(savePendingFixButton_, &QToolButton::clicked, this, &DataTransferPane::savePendingDdlRewrite);
    connect(aiFixPendingButton_, &QToolButton::clicked, this, &DataTransferPane::triggerAiFixForPendingError);
    connect(retrySingleButton_, &QToolButton::clicked, this, &DataTransferPane::retrySinglePendingError);
    connect(batchRetryButton_, &QToolButton::clicked, this, &DataTransferPane::batchRetryPendingErrors);
    connect(exportFailedSqlButton_, &QToolButton::clicked, this, &DataTransferPane::exportFailedPendingSql);
    connect(markResolvedButton_, &QToolButton::clicked, this, &DataTransferPane::markSelectedPendingResolved);

    connect(runVerifyButton_, &QToolButton::clicked, this, &DataTransferPane::runVerificationAsync);
    connect(verifySampleTable_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onSampleDiffSelected(); });
    connect(verifySampleTable_, &QTableView::clicked,
            this, [this](const QModelIndex &) { onSampleDiffSelected(); });
    connect(copySampleDiffButton_, &QToolButton::clicked, this, &DataTransferPane::copySelectedSampleDiff);
    connect(exportSingleSampleDiffButton_, &QToolButton::clicked,
            this, [this] { exportSampleDiffReportFile(true); });
    connect(exportAllSampleDiffButton_, &QToolButton::clicked,
            this, [this] { exportSampleDiffReportFile(false); });
    connect(jumpInvalidFixButton_, &QToolButton::clicked, this, [this] {
        const int tabIdx = verifySubTabs_->currentIndex();
        QPair<QString, QString> target;
        if (tabIdx == 1) {
            const auto idx = verifyRowCountTable_->currentIndex();
            target = verifyRowCountModel_->schemaAndNameAt(idx.row());
        } else if (tabIdx == 2) {
            const auto idx = verifyRoutineTable_->currentIndex();
            target = verifyRoutineModel_->schemaAndNameAt(idx.row());
        } else if (tabIdx == 3) {
            const auto idx = verifySampleTable_->currentIndex();
            target = verifySampleModel_->schemaAndNameAt(idx.row());
        } else if (tabIdx == 4) {
            const auto idx = verifyFkTable_->currentIndex();
            target = verifyFkModel_->schemaAndNameAt(idx.row());
        }
        jumpToPendingFixForObject(target.first, target.second);
    });

    connect(reportKindFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyReportFilters(); });
    connect(reportStatusFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { applyReportFilters(); });
    connect(reportSearchInput_, &QLineEdit::textChanged,
            this, [this](const QString &) { applyReportFilters(); });
    connect(reportTableView_->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onReportObjectSelected(); });
    connect(reportTableView_, &QTableView::doubleClicked,
            this, [this](const QModelIndex &) { jumpToSelectedReportObjectError(true); });
    connect(reportJumpErrorButton_, &QToolButton::clicked,
            this, [this] { jumpToSelectedReportObjectError(false); });
    connect(reportResolveWarningButton_, &QToolButton::clicked,
            this, &DataTransferPane::resolveSelectedReportWarning);
    connect(copyReportDiagnosticButton_, &QToolButton::clicked,
            this, &DataTransferPane::copyReportDiagnosticBundle);
    connect(exportReportSingleErrorButton_, &QToolButton::clicked,
            this, &DataTransferPane::exportSingleReportObjectError);
    connect(generateAiReportButton_, &QToolButton::clicked, this, &DataTransferPane::generateAiReportSummaryAsync);
    connect(aiVerifyAttributionButton_, &QToolButton::clicked, this, &DataTransferPane::runAiVerificationAttributionAsync);
    connect(exportReportPdfButton_, &QToolButton::clicked, this, &DataTransferPane::exportMigrationPdfReport);
    connect(exportReportDocxButton_, &QToolButton::clicked, this, &DataTransferPane::exportMigrationDocxReport);
    connect(exportReportCsvButton_, &QToolButton::clicked, this, &DataTransferPane::exportMigrationCsvReport);
    if (openSummaryReportButton_) {
        connect(openSummaryReportButton_, &QToolButton::clicked, this, [this] {
            if (resultSubTabs_ && reportDashboard_)
                resultSubTabs_->setCurrentWidget(reportDashboard_);
        });
    }
    if (reportDashboard_) {
        connect(reportDashboard_, &MigrationReportDashboard::exportHtmlRequested,
                this, &DataTransferPane::exportMigrationHtmlReport);
        connect(reportDashboard_, &MigrationReportDashboard::exportPdfRequested,
                this, &DataTransferPane::exportMigrationPdfReport);
        connect(reportDashboard_, &MigrationReportDashboard::exportDocxRequested,
                this, &DataTransferPane::exportMigrationDocxReport);
        connect(reportDashboard_, &MigrationReportDashboard::exportCsvRequested,
                this, &DataTransferPane::exportMigrationCsvReport);
    }
}

// ============================================================================
// Connection & Schema Management
// ============================================================================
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
}

void DataTransferPane::onConnectionChanged(Side side) {
    const auto profileOpt = findProfile(currentProfileId(side));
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
    updateActionStates();
}

void DataTransferPane::loadSourceSchemas(bool autoAssess) {
    if (busy_ || externalBusy_)
        return;

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;

    std::optional<quesail::ConnectionProfile> dstProfile;
    const QString dstId = currentProfileId(Side::Target);
    if (!dstId.isEmpty()) {
        if (const auto rawDst = findProfile(dstId);
            rawDst && (rawDst->secretsLoaded || rawDst->savePassword ||
                       rawDst->credentialSource != quesail::CredentialSource::Prompt ||
                       quesail::isFileDatabase(rawDst->driver))) {
            dstProfile = authenticateProfile(dstId);
        }
    }

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    struct Outcome {
        QVector<quesail::MigrationSchemaSummary> srcSchemas;
        QVector<quesail::MigrationSchemaSummary> dstSchemas;
        QString error;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([src = *srcProfile, dstProfile, cancel, out] {
        try {
            out->srcSchemas = quesail::discoverMigrationSchemas(src, cancel);
            if (dstProfile && !(cancel && cancel->load()))
                out->dstSchemas = quesail::discoverMigrationSchemas(*dstProfile, cancel);
        } catch (const std::exception &e) {
            out->error = QString::fromUtf8(e.what());
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, autoAssess, srcId = srcProfile->id, dstProfile] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        if (!out->error.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("加载 Schema 失败"), out->error);
            updateActionStates();
            return;
        }

        sourceSchemaSummaries_ = out->srcSchemas;
        discoveredSourceSchemas_.clear();
        const QString prevSelected = sourceSchemaSelect_->currentData().toString();
        {
            QSignalBlocker b(sourceSchemaSelect_);
            sourceSchemaSelect_->clear();
            for (const auto &s : sourceSchemaSummaries_) {
                discoveredSourceSchemas_ << s.name;
                const QString label = quesail::trText(QStringLiteral("%1 (%2 对象 · %3)"))
                                          .arg(s.name)
                                          .arg(s.objectCount)
                                          .arg(quesail::formatMigrationBytes(s.estimatedBytes));
                sourceSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), label, s.name);
                sourceSchemaSelect_->setItemData(
                    sourceSchemaSelect_->count() - 1,
                    quesail::trText(QStringLiteral("%1 个对象 · 约 %2"))
                        .arg(s.objectCount)
                        .arg(quesail::formatMigrationBytes(s.estimatedBytes)),
                    Qt::ToolTipRole);
            }
            if (!prevSelected.isEmpty()) {
                const int idx = sourceSchemaSelect_->findData(prevSelected);
                if (idx >= 0)
                    sourceSchemaSelect_->setCurrentIndex(idx);
            }
        }
        if (checkedSourceSchemas_.isEmpty() && !sourceSchemaSelect_->currentData().toString().isEmpty()) {
            checkedSourceSchemas_.insert(sourceSchemaSelect_->currentData().toString());
        }
        rebuildMultiSchemaMenu();
        syncMultiSchemaButtonLabel();

        if (dstProfile) {
            discoveredTargetSchemas_.clear();
            for (const auto &s : out->dstSchemas)
                discoveredTargetSchemas_ << s.name;
            QString preferred = selectedTargetSchema();
            if (preferred.isEmpty())
                preferred = sourceSchemaSelect_->currentData().toString();
            {
                QSignalBlocker b(targetSchemaSelect_);
                targetSchemaSelect_->clear();
                for (const auto &name : discoveredTargetSchemas_)
                    targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), name, name);
                auto ensureCandidate = [&](const QString &cand) {
                    if (cand.isEmpty() || targetSchemaSelect_->findData(cand) >= 0)
                        return;
                    targetSchemaSelect_->addItem(
                        quesail::ui::objectIcon(QStringLiteral("schema")),
                        quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(cand),
                        cand);
                };
                for (const QString &srcSchema : selectedSourceSchemas())
                    ensureCandidate(srcSchema);
                ensureCandidate(customTargetSchema_);
                if (!preferred.isEmpty()) {
                    const int idx = targetSchemaSelect_->findData(preferred);
                    if (idx >= 0)
                        targetSchemaSelect_->setCurrentIndex(idx);
                }
            }
        }
        refreshTargetInspection();
        updateActionStates();
        if (autoAssess)
            collectPortraitAndStrategy(false);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::loadTargetSchemas(const QString &preferredSchema) {
    if (busy_ || externalBusy_)
        return;

    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    struct Outcome {
        QVector<quesail::MigrationSchemaSummary> schemas;
        QString error;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([dst = *dstProfile, cancel, out] {
        try {
            out->schemas = quesail::discoverMigrationSchemas(dst, cancel);
        } catch (const std::exception &e) {
            out->error = QString::fromUtf8(e.what());
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, preferredSchema] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        if (!out->error.isEmpty()) {
            quesail::ui::MessageDialog::warning(this, QStringLiteral("加载目标 Schema 失败"), out->error);
            updateActionStates();
            return;
        }

        discoveredTargetSchemas_.clear();
        for (const auto &s : out->schemas)
            discoveredTargetSchemas_ << s.name;

        const QString targetChoice = !preferredSchema.isEmpty() ? preferredSchema : selectedTargetSchema();
        {
            QSignalBlocker b(targetSchemaSelect_);
            targetSchemaSelect_->clear();
            for (const auto &name : discoveredTargetSchemas_)
                targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), name, name);
            auto ensureCandidate = [&](const QString &cand) {
                if (cand.isEmpty() || targetSchemaSelect_->findData(cand) >= 0)
                    return;
                targetSchemaSelect_->addItem(
                    quesail::ui::objectIcon(QStringLiteral("schema")),
                    quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(cand),
                    cand);
            };
            for (const QString &srcSchema : selectedSourceSchemas())
                ensureCandidate(srcSchema);
            ensureCandidate(customTargetSchema_);
            if (!targetChoice.isEmpty()) {
                const int idx = targetSchemaSelect_->findData(targetChoice);
                if (idx >= 0)
                    targetSchemaSelect_->setCurrentIndex(idx);
            }
        }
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

    const bool canInspectSilently = dstProfileOpt->secretsLoaded || dstProfileOpt->savePassword ||
                                    dstProfileOpt->credentialSource != quesail::CredentialSource::Prompt ||
                                    quesail::isFileDatabase(dstProfileOpt->driver);

    if (!canInspectSilently || busy_ || externalBusy_) {
        const bool exists = discoveredTargetSchemas_.contains(targetSchema, Qt::CaseInsensitive);
        applyBadgeStyle(targetStatusBadge_,
                        exists ? QStringLiteral("已存在") : QStringLiteral("将自动创建"),
                        exists ? QStringLiteral("success") : QStringLiteral("warning"));
        return;
    }

    const auto authProfile = authenticateProfile(dstProfileOpt->id);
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
        auto *emptyAct = multiSchemaMenu_->addAction(QStringLiteral("请先点击「加载 Schema」"));
        emptyAct->setEnabled(false);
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

    const QString srcId = currentProfileId(Side::Source);
    const QString dstId = currentProfileId(Side::Target);
    const QString srcSchema = selectedSourceSchemas().isEmpty() ? QString{} : selectedSourceSchemas().first();
    const QString dstSchema = selectedTargetSchema();

    {
        QSignalBlocker b1(sourceConnSelect_);
        QSignalBlocker b2(targetConnSelect_);
        const int sIdx = sourceConnSelect_->findData(dstId);
        const int tIdx = targetConnSelect_->findData(srcId);
        if (sIdx >= 0)
            sourceConnSelect_->setCurrentIndex(sIdx);
        if (tIdx >= 0)
            targetConnSelect_->setCurrentIndex(tIdx);
    }

    onConnectionChanged(Side::Source);
    onConnectionChanged(Side::Target);
    if (!dstSchema.isEmpty())
        setSourceSelection(dstId, dstSchema);
    if (!srcSchema.isEmpty())
        setTargetSelection(srcId, srcSchema);
    updateActionStates();
}

// ============================================================================
// Page 1 Actions: Portrait, Strategy, Pre-Checks, Checkpoints, PDF
// ============================================================================
void DataTransferPane::collectPortraitAndStrategy(bool advanceToPage2) {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfileOpt = findProfile(currentProfileId(Side::Target));
    const quesail::DatabaseKind targetKind = dstProfileOpt ? dstProfileOpt->driver : srcProfile->driver;

    std::optional<quesail::ConnectionProfile> dstAuthProfile;
    if (dstProfileOpt &&
        (dstProfileOpt->secretsLoaded || dstProfileOpt->savePassword ||
         dstProfileOpt->credentialSource != quesail::CredentialSource::Prompt ||
         quesail::isFileDatabase(dstProfileOpt->driver))) {
        dstAuthProfile = authenticateProfile(dstProfileOpt->id);
    }

    const QStringList schemas = selectedSourceSchemas();
    const QString targetSchema = selectedTargetSchema();
    const double indexOverhead = indexOverheadSpin_ ? indexOverheadSpin_->value() : 1.3;

    currentTask_.status = quesail::MigrationTaskStatus::Profiling;
    updateTaskStatusBadge();

    setTaskBusy(true);
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;

    struct Outcome {
        quesail::SourceDatabasePortrait portrait;
        quesail::TargetDatabasePortrait targetPortrait;
        bool hasTargetPortrait = false;
        quesail::MigrationStrategy strategy;
        QString error;
    };
    auto out = std::make_shared<Outcome>();
    QPointer<DataTransferPane> guarded(this);

    auto *thread = QThread::create([src = *srcProfile, schemas, targetKind, dstAuthProfile,
                                    targetSchema, indexOverhead, cancel, out] {
        try {
            out->portrait = quesail::collectSourcePortrait(src, schemas, targetKind, cancel);
            if (!(cancel && cancel->load()))
                out->strategy = quesail::generateMigrationStrategy(out->portrait, targetKind);
            if (dstAuthProfile && !(cancel && cancel->load())) {
                out->targetPortrait = quesail::collectTargetPortrait(
                    *dstAuthProfile, targetSchema, &out->portrait, indexOverhead, cancel);
                out->hasTargetPortrait = true;
            }
        } catch (const std::exception &e) {
            out->error = QString::fromUtf8(e.what());
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, advanceToPage2] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        if (!out->error.isEmpty()) {
            currentTask_.status = quesail::MigrationTaskStatus::Pending;
            updateTaskStatusBadge();
            appendTaskLog(QStringLiteral("S1"), QStringLiteral("ERROR"), {}, out->error);
            quesail::ui::MessageDialog::warning(this, QStringLiteral("采集源库画像失败"), out->error);
            updateActionStates();
            return;
        }

        currentPortrait_ = std::move(out->portrait);
        currentStrategy_ = std::move(out->strategy);
        if (out->hasTargetPortrait)
            currentTargetPortrait_ = std::move(out->targetPortrait);

        currentTask_.status = quesail::MigrationTaskStatus::Pending;
        appendTaskLog(QStringLiteral("S1"), QStringLiteral("INFO"),
                      selectedSourceSchemas().join(QStringLiteral(",")),
                      quesail::trText(QStringLiteral("采集源库画像完成（%1 对象，%2）"))
                          .arg(currentStrategy_.totalObjects)
                          .arg(quesail::formatMigrationBytes(currentPortrait_.totalEstimatedBytes)));
        if (out->hasTargetPortrait) {
            appendTaskLog(QStringLiteral("S2"), QStringLiteral("INFO"),
                          selectedTargetSchema(),
                          quesail::trText(QStringLiteral("采集目标库画像完成（空间状态：%1）"))
                              .arg(currentTargetPortrait_.spaceStatus));
        }

        refreshPortraitView();
        refreshTargetPortraitView();
        updatePage2SummaryBadges();
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
        updateActionStates();

        if (advanceToPage2) {
            setCurrentPageIndex(PageObjectsPolicy);
            if (currentPlan_.objects.isEmpty())
                planObjectsAsync(false);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
}

void DataTransferPane::collectTargetPortraitAsync() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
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

void DataTransferPane::runPreChecksAsync() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
    if (!dstProfile)
        return;

    const QStringList srcSchemas = selectedSourceSchemas();
    const QString dstSchema = selectedTargetSchema();
    const auto portraitCopy = currentPortrait_;
    const bool hasPortrait = (portraitCopy.databaseKind != quesail::DatabaseKind::Unknown);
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
        } catch (const std::exception &e) {
            out->error = QString::fromUtf8(e.what());
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, out, dstSchema] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        if (!out->error.isEmpty()) {
            currentTask_.status = quesail::MigrationTaskStatus::Pending;
            updateTaskStatusBadge();
            appendTaskLog(QStringLiteral("S3"), QStringLiteral("ERROR"), dstSchema, out->error);
            quesail::ui::MessageDialog::warning(this, QStringLiteral("迁移前检查失败"), out->error);
            updateActionStates();
            return;
        }

        currentPreChecks_ = std::move(out->checks);
        if (out->hasTargetPortrait) {
            currentTargetPortrait_ = std::move(out->targetPortrait);
            refreshTargetPortraitView();
        }
        currentTask_.status = quesail::MigrationTaskStatus::Pending;
        appendTaskLog(QStringLiteral("S3"), QStringLiteral("INFO"), dstSchema,
                      quesail::trText(QStringLiteral("迁移前检查完成（共 %1 项）")).arg(currentPreChecks_.size()));
        preCheckModel_->refresh();
        if (preCheckTab_)
            assessTabs_->setCurrentWidget(preCheckTab_);
        if (!currentPreChecks_.isEmpty())
            preCheckTableView_->selectRow(0);
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        refreshTaskSelector();
        updateTaskStatusBadge();
        updateActionStates();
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
                           ckpt.sourceSchemas.isEmpty() ? QString{} : ckpt.sourceSchemas.first());
        checkedSourceSchemas_.clear();
        for (const QString &s : ckpt.sourceSchemas)
            checkedSourceSchemas_.insert(s);
        syncMultiSchemaButtonLabel();
    }
    if (!ckpt.targetProfileId.isEmpty())
        setTargetSelection(ckpt.targetProfileId, ckpt.targetSchema);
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
    objectModel_->setFilters(activeTreeKindFilter_, activeTreeSchemaFilter_,
                             objectSearchInput_->text(), false, {}, activeTreeStageFilter_);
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

    currentPlan_.identifierCasePolicy = casePolicy;
    currentPlan_.caseSensitiveMatching = caseSensitive;
    currentTask_.lengthPolicy = policy;
    currentTask_.options.lengthPolicy = policy;
    currentTask_.options.identifierCasePolicy = casePolicy;
    currentTask_.options.caseSensitiveMatching = caseSensitive;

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

    const auto srcProfile = authenticateProfile(currentProfileId(Side::Source));
    if (!srcProfile)
        return;
    const auto dstProfile = authenticateProfile(currentProfileId(Side::Target));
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
        quesail::applyIdentifierCaseAndSchemaPolicy(src, dst, currentPlan_, casePolicy, caseSensitive);

        // Phase 3: Mount & pre-apply verified L4 dialect KB rules before any execution retry
        quesail::loadMigrationKnowledgeBase(workspaceDataDirectory(), knowledgeBase_);
        quesail::syncMigrationMemoryL1(currentMemory_, currentTask_, &currentPlan_);
        const auto l4Res = quesail::applyKnowledgeBaseToMigrationPlan(
            currentPlan_, currentMemory_, knowledgeBase_, src.driver, dst.driver, taskDirectory());
        if (copilotPanel_) {
            copilotPanel_->setKnowledgeBase(knowledgeBase_);
            copilotPanel_->setMemory(currentMemory_);
            if (l4Res.objectsUpdated > 0) {
                copilotPanel_->appendActivityLine(
                    quesail::trText(QStringLiteral("新任务规划自动命中 L4 跨任务方言知识库，已在零重试前预优化 %1 个对象 DDL（应用 %2 条规则）"))
                        .arg(l4Res.objectsUpdated)
                        .arg(l4Res.rulesAppliedCount));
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
    const bool dark = quesail::ui::currentThemeMode() == quesail::ui::ThemeMode::Dark;
    const QColor removedColor = dark ? QColor(QStringLiteral("#451a1d")) : QColor(QStringLiteral("#fee2e2"));
    const QColor addedColor = dark ? QColor(QStringLiteral("#143326")) : QColor(QStringLiteral("#dcfce7"));
    const QColor modifiedColor = dark ? QColor(QStringLiteral("#422006")) : QColor(QStringLiteral("#fef3c7"));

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
    if (isTaskArchived())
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
        *out = quesail::runRuleBasedRoutineConversion(ctx);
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
                                        : (aiAutoRetryCheck_->isChecked() ? aiMaxRoundsInput_->value() : 0);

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

        if (targetObjectKey == activePreviewObjectKey_ && aiAutoRetryCheck_->isChecked() &&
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

        if (targetObjectKey == activePreviewObjectKey_ && aiAutoRetryCheck_->isChecked() && remainingAutoRounds > 0) {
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

    totalProgressBar_->setRange(0, 100);
    totalProgressBar_->setValue(0);
    s4ProgressBar_->setValue(0);
    s5ProgressBar_->setValue(0);
    s6ProgressBar_->setValue(0);
    tableProgressBar_->setValue(0);
    viewProgressBar_->setValue(0);
    routineProgressBar_->setValue(0);
    otherProgressBar_->setValue(0);
    currentStepLabel_->setText(QStringLiteral("当前步骤：S4 对象定义"));
    kpiActiveThreadsLabel_->setText(QStringLiteral("活跃线程：0"));
    kpiElapsedEtaLabel_->setText(QStringLiteral("已耗时：0 ms / 预计剩余：计算中"));
    liveErrorJumpButton_->hide();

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

    const auto remoteReq = resolveRemoteAiRequest(dataDirectory_);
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

    auto *thread = QThread::create([this, guarded, src = *srcProfile, dst = *dstProfile,
                                    planPtr, opts, ckptPtr, reportPtr, preConvPtr, memPtr, kbCopy,
                                    maOpts, srcVer, dstVer, dir, remoteReq, cancel, pauseFlag] {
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
                QMetaObject::invokeMethod(
                    this,
                    [guarded, manualPending] {
                        if (!guarded)
                            return;
                        guarded->appendTaskLog(
                            QStringLiteral("S4"), QStringLiteral("INFO"), guarded->currentTask_.taskId,
                            quesail::trText(QStringLiteral("检测到 %1 个高风险对象，已启动后台并行 AI 等价转换（与表结构/数据迁移并发执行）..."))
                                .arg(manualPending));
                        if (guarded->copilotPanel_) {
                            guarded->copilotPanel_->appendActivityLine(
                                quesail::trText(QStringLiteral("S4 并行 AI 预转换：已与迁移任务同步启动，处理 %1 个高风险对象")).arg(manualPending));
                        }
                    },
                    Qt::QueuedConnection);

                aiState = std::make_shared<ParallelAiState>();
                aiPlanCopy = std::make_shared<quesail::MigrationTaskPlan>(*planPtr);
                aiMemCopy = std::make_shared<quesail::MigrationTaskMemory>(*memPtr);

                aiThread = QThread::create([this, guarded, src, dst, aiPlanCopy, aiMemCopy, aiState, preConvPtr,
                                            kbCopy, maOpts, srcVer, dstVer, dir, remoteReq, cancel]() mutable {
                    const auto finishGuard = qScopeGuard([aiState] {
                        QMutexLocker lk(&aiState->mutex);
                        aiState->allDone = true;
                        aiState->cond.wakeAll();
                    });
                    const auto invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
                    const auto toolInvoker = quesail::makeBlockingRemoteToolAiInvoker(*remoteReq, 45000);
                    auto preCb = [this, guarded](const quesail::MigrationAutoHealEvent &ev) {
                        QMetaObject::invokeMethod(
                            this,
                            [guarded, ev] {
                                if (guarded && guarded->copilotPanel_) {
                                    guarded->copilotPanel_->appendActivityLine(
                                        QStringLiteral("[%1] %2: %3").arg(ev.status, ev.objectKey, ev.detail));
                                }
                            },
                            Qt::QueuedConnection);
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
            [this, guarded](const quesail::MigrationProgressUpdate &u) {
                QMetaObject::invokeMethod(
                    this,
                    [guarded, u] {
                        if (!guarded)
                            return;
                        guarded->applyProgressUpdateToUi(u);
                    },
                    Qt::QueuedConnection);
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
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, planPtr, ckptPtr, reportPtr, preConvPtr, memPtr,
                                               src = *srcProfile, dst = *dstProfile] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activePause_.reset();
        activeThread_.clear();

        currentMemory_ = *memPtr;
        currentPlan_ = std::move(*planPtr);
        currentCheckpoint_ = std::move(*ckptPtr);
        lastSourceProfile_ = src;
        lastTargetProfile_ = dst;
        objectModel_->setPlan(&currentPlan_);
        rebuildObjectTree();
        applyObjectFilters();
        refreshPreviewObjectList();
        refreshRemigrateTableSelector();
        refreshCheckpointSelector();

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

        if (!reportPtr->paused && !reportPtr->cancelled && !reportPtr->errors.isEmpty() &&
            currentMemory_.autonomyMode == quesail::MigrationAiAutonomyMode::GuardedAutoHeal) {
            runAiBatchAutoHealAsync(true);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    startSizedWorkerThread(thread);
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

    auto *thread = QThread::create([this, guarded, src = *srcProfile, dst = *dstProfile,
                                    planPtr, objectKey, opts, ckptPtr, reportPtr, cancel] {
        *reportPtr = quesail::remigrateSingleTable(
            src, dst, *planPtr, objectKey, opts, ckptPtr.get(), cancel,
            [this, guarded](const quesail::MigrationProgressUpdate &u) {
                QMetaObject::invokeMethod(
                    this,
                    [guarded, u] {
                        if (!guarded)
                            return;
                        guarded->applyProgressUpdateToUi(u);
                    },
                    Qt::QueuedConnection);
            });
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, planPtr, ckptPtr, reportPtr, objectKey,
                                               src = *srcProfile, dst = *dstProfile] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();

        currentPlan_ = std::move(*planPtr);
        currentCheckpoint_ = std::move(*ckptPtr);
        lastSourceProfile_ = src;
        lastTargetProfile_ = dst;
        objectModel_->setPlan(&currentPlan_);
        refreshPreviewObjectList();
        refreshRemigrateTableSelector();
        refreshCheckpointSelector();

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
        *okOut = quesail::sendMigrationWebhookNotification(url, payload, errOut.get());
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
    if (!err || busy_ || externalBusy_ || isTaskArchived())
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
        *out = quesail::runRuleBasedRoutineConversion(ctx);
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
        *retryReport = quesail::retryFailedMigrationObjects(
            src, dst, *planPtr, opts, targetKeys, prevErrors, ckptPtr.get(), cancel);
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
        *retryReport = quesail::retryFailedMigrationObjects(
            src, dst, *planPtr, opts, targetKeys, prevErrors, ckptPtr.get(), cancel);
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

    auto *thread = QThread::create([src = *srcProfile, dst = *dstProfile, planSnap, sampleRows, cancel, verOut] {
        try {
            *verOut = quesail::runPostMigrationVerification(src, dst, planSnap, sampleRows, cancel);
        } catch (const std::exception &) {
        }
    });
    activeThread_ = thread;

    connect(thread, &QThread::finished, this, [this, guarded, verOut] {
        if (!guarded)
            return;
        setTaskBusy(false);
        activeCancel_.reset();
        activeThread_.clear();
        lastReport_.verification = *verOut;
        populateVerificationTables(*verOut);
        syncCurrentTaskSnapshot();
        persistCurrentTask();
        updateActionStates();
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

void DataTransferPane::updateActionStates() {
    const bool locked = busy_ || externalBusy_;
    const bool archived = isTaskArchived();
    const bool editable = !locked && !archived;
    const bool hasSource = !currentProfileId(Side::Source).isEmpty();
    const bool hasTarget = !currentProfileId(Side::Target).isEmpty();
    const bool hasEndpoints = hasSource && hasTarget;
    const bool hasPlanObjects = !currentPlan_.objects.isEmpty();
    const bool hasSelectedObjects = objectModel_ && objectModel_->selectedCount() > 0;
    const bool hasActivePreview = !activePreviewObjectKey_.isEmpty();
    const bool isRunningPauseable = busy_ && activePause_ != nullptr;
    const bool isPaused = activePause_ && activePause_->load();

    // Task List buttons
    const QStringList selectedIds = selectedListTaskIds();
    const int selectedCount = selectedIds.size();
    const bool hasListSelection = !selectedListTaskId().isEmpty();
    const bool hasAnyTasks = taskListModel_ && taskListModel_->rowCount() > 0;
    if (createTaskListButton_)
        createTaskListButton_->setEnabled(!locked);
    if (openTaskListButton_)
        openTaskListButton_->setEnabled(hasListSelection);
    if (editTaskListButton_)
        editTaskListButton_->setEnabled(!locked && hasListSelection);
    if (selectAllTasksButton_)
        selectAllTasksButton_->setEnabled(!locked && hasAnyTasks);
    if (clearTaskSelectionButton_)
        clearTaskSelectionButton_->setEnabled(!locked && taskListModel_ && !taskListModel_->checkedVisibleTaskIds().isEmpty());
    if (deleteTaskListButton_) {
        deleteTaskListButton_->setEnabled(!locked && selectedCount > 0);
        deleteTaskListButton_->setText(selectedCount > 1
                                           ? quesail::trText(QStringLiteral("删除所选 (%1)")).arg(selectedCount)
                                           : QStringLiteral("删除任务"));
    }
    if (refreshTaskListButton_)
        refreshTaskListButton_->setEnabled(!locked);

    // Top Task Bar
    if (backToTaskListButton_)
        backToTaskListButton_->setEnabled(true);
    if (renameTaskButton_)
        renameTaskButton_->setEnabled(editable && !currentTask_.taskId.isEmpty());
    if (taskSelect_)
        taskSelect_->setEnabled(!locked);
    if (newTaskButton_)
        newTaskButton_->setEnabled(!locked);
    if (confirmTaskButton_) {
        const bool canConfirm = editable &&
                                currentTask_.status != quesail::MigrationTaskStatus::Confirmed &&
                                (!lastReport_.objects.isEmpty() ||
                                 currentTask_.status == quesail::MigrationTaskStatus::Completed ||
                                 currentTask_.status == quesail::MigrationTaskStatus::CompletedWithErrors);
        confirmTaskButton_->setEnabled(canConfirm);
    }
    if (archiveTaskButton_)
        archiveTaskButton_->setEnabled(editable && !currentTask_.taskId.isEmpty());

    // Stepper
    for (auto *btn : stepButtons_) {
        if (btn)
            btn->setEnabled(!locked || btn->isChecked());
    }

    // Page 1
    sourceConnSelect_->setEnabled(editable);
    sourceSchemaSelect_->setEnabled(editable && sourceSchemaSelect_->count() > 0);
    multiSchemaButton_->setEnabled(editable && hasSource);
    loadSchemasButton_->setEnabled(editable && hasSource);
    targetConnSelect_->setEnabled(editable);
    targetSchemaSelect_->setEnabled(editable && targetSchemaSelect_->count() > 0);
    newTargetSchemaButton_->setEnabled(editable && hasTarget);
    swapButton_->setEnabled(editable && hasEndpoints);

    const bool hasCkpt = !checkpointSelect_->currentData().toString().isEmpty();
    checkpointSelect_->setEnabled(editable && hasCkpt);
    resumeCheckpointButton_->setEnabled(editable && hasCkpt);
    deleteCheckpointButton_->setEnabled(editable && hasCkpt);

    const auto preIdx = preCheckTableView_->currentIndex();
    const auto *preItem = preIdx.isValid() ? preCheckModel_->itemAt(preIdx.row()) : nullptr;
    overridePreCheckButton_->setEnabled(editable && preItem && preItem->canForceOverride);
    if (indexOverheadSpin_)
        indexOverheadSpin_->setEnabled(editable);
    if (collectTargetPortraitButton_)
        collectTargetPortraitButton_->setEnabled(editable && hasTarget);
    collectPortraitButton_->setEnabled(editable && hasSource);
    preCheckButton_->setEnabled(editable && hasEndpoints);
    const bool hasPortraitOrChecks = currentPortrait_.databaseKind != quesail::DatabaseKind::Unknown || !currentPreChecks_.isEmpty();
    if (aiAssessButton_)
        aiAssessButton_->setEnabled(editable && hasPortraitOrChecks);
    if (applyAiStrategyButton_)
        applyAiStrategyButton_->setEnabled(editable && lastAiAssessAdvice_.has_value());
    exportAssessmentPdfButton_->setEnabled(!locked && hasPortraitOrChecks);
    if (exportAssessmentDocxButton_)
        exportAssessmentDocxButton_->setEnabled(!locked && hasPortraitOrChecks);
    skipAssessButton_->setEnabled(editable && hasEndpoints);
    assessNextButton_->setEnabled(editable && hasEndpoints);

    // Page 2
    selectionModeSelect_->setEnabled(editable);
    objectConflictSelect_->setEnabled(editable);
    dataConflictSelect_->setEnabled(editable);
    objectSearchInput_->setEnabled(!locked);
    planObjectsButton_->setEnabled(editable && hasEndpoints);
    selectAllButton_->setEnabled(editable && hasPlanObjects);
    deselectAllButton_->setEnabled(editable && hasPlanObjects);
    if (lengthMultiplierSelect_)
        lengthMultiplierSelect_->setEnabled(editable);
    if (promoteOverLimitCheck_)
        promoteOverLimitCheck_->setEnabled(editable);
    if (widenCharToVarcharCheck_)
        widenCharToVarcharCheck_->setEnabled(editable);
    if (identifierCaseSelect_)
        identifierCaseSelect_->setEnabled(editable);
    if (caseSensitiveCheck_)
        caseSensitiveCheck_->setEnabled(editable);
    if (applyLengthPolicyButton_) {
        applyLengthPolicyButton_->setEnabled(editable && hasPlanObjects && hasTarget);
    }
    if (splitConstraintsCheck_)
        splitConstraintsCheck_->setEnabled(editable);
    if (disableTriggersCheck_)
        disableTriggersCheck_->setEnabled(editable);
    {
        const auto objIdx = objectTableView_->currentIndex();
        const auto *selObj = objIdx.isValid() ? objectModel_->objectAtVisibleRow(objIdx.row()) : nullptr;
        const bool isSubObj = objIdx.isValid() && objectModel_->subObjectAtVisibleRow(objIdx.row()) != nullptr;
        const bool canEditSlice = editable && selObj && selObj->kind == quesail::MigrationObjectKind::Table && !isSubObj;
        tableWhereInput_->setEnabled(canEditSlice);
        splitColumnInput_->setEnabled(canEditSlice);
        splitStartInput_->setEnabled(canEditSlice);
        splitEndInput_->setEnabled(canEditSlice);
        splitChunksInput_->setEnabled(canEditSlice);
        applyTableFilterButton_->setEnabled(canEditSlice);
    }
    toPreviewButton_->setEnabled(editable && hasEndpoints);

    // Page 3
    const bool isPreviewDataRow = !activePreviewObjectKey_.isEmpty() &&
                                  findTablePlanForDataKeyConst(currentPlan_, activePreviewObjectKey_) != nullptr;
    const auto *activePreviewSub = hasActivePreview
                                       ? findSubObjectPlanConst(currentPlan_, activePreviewObjectKey_, nullptr)
                                       : nullptr;
    const bool previewAllowsAi = !activePreviewSub || activePreviewSub->allowAiSuggestion;
    previewFilterSelect_->setEnabled(!locked);
    targetDdlEditor_->setReadOnly(archived || isPreviewDataRow);
    saveDdlEditButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow);
    if (applyDegradedButton_) {
        applyDegradedButton_->setEnabled(
            editable && activePreviewSub && !activePreviewSub->degradedDdl.trimmed().isEmpty() &&
            !activePreviewSub->manuallyEdited);
    }
    revertDdlButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow);
    copyDdlButton_->setEnabled(hasActivePreview && !targetDdlEditor_->textSnapshot().trimmed().isEmpty());
    if (copyPreviewDiagnosticButton_)
        copyPreviewDiagnosticButton_->setEnabled(hasActivePreview);
    aiSuggestButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow && previewAllowsAi);
    if (adversarialRefineButton_)
        adversarialRefineButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow && previewAllowsAi);
    if (aiPreConvertButton_)
        aiPreConvertButton_->setEnabled(editable && hasSelectedObjects);
    testCompileButton_->setEnabled(editable && hasActivePreview && !isPreviewDataRow && hasTarget);
    applyAiChangesButton_->setEnabled(editable && hasActivePreview && !currentAiSuggestion_.changes.isEmpty());
    copyAiSqlButton_->setEnabled(!currentAiSuggestion_.convertedCode.trimmed().isEmpty());
    exportAiSqlButton_->setEnabled(!currentAiSuggestion_.convertedCode.trimmed().isEmpty());
    exportAllSqlButton_->setEnabled(!locked && hasSelectedObjects);
    toExecuteButton_->setEnabled(editable && hasEndpoints);

    // Page 4
    batchSizeInput_->setEnabled(editable);
    if (workerThreadsInput_)
        workerThreadsInput_->setEnabled(editable);
    chunkTxCheck_->setEnabled(editable);
    continueOnErrorCheck_->setEnabled(editable);
    rateRowsInput_->setEnabled(editable);
    rateMbInput_->setEnabled(editable);
    sampleVerifyRowsInput_->setEnabled(editable);
    if (webhookUrlInput_)
        webhookUrlInput_->setEnabled(editable);
    if (notifyCompleteCheck_)
        notifyCompleteCheck_->setEnabled(editable);
    if (notifyFailureCheck_)
        notifyFailureCheck_->setEnabled(editable);
    if (notifyPauseCheck_)
        notifyPauseCheck_->setEnabled(editable);

    const bool hasRemigrateTable = remigrateTableSelect_ && !remigrateTableSelect_->currentData().toString().isEmpty();
    if (remigrateTableSelect_)
        remigrateTableSelect_->setEnabled(editable && hasRemigrateTable);
    if (remigrateTableButton_)
        remigrateTableButton_->setEnabled(editable && hasRemigrateTable && hasEndpoints);

    runMigrationButton_->setEnabled(editable && hasEndpoints);
    pauseMigrationButton_->setEnabled(isRunningPauseable && !isPaused);
    resumeMigrationButton_->setEnabled(isRunningPauseable && isPaused);
    stopButton_->setEnabled(busy_);

    // Page 5
    const bool hasErrors = !lastReport_.errors.isEmpty();
    const bool hasPendingSelected = pendingErrorTableView_->currentIndex().isValid();
    pendingFixDdlEditor_->setReadOnly(archived);
    exportFailedSqlButton_->setEnabled(!locked && hasErrors);
    batchRetryButton_->setEnabled(editable && hasErrors && hasEndpoints);
    markResolvedButton_->setEnabled(editable && hasErrors);
    savePendingFixButton_->setEnabled(editable && hasPendingSelected);
    if (copyPendingDiagnosticButton_)
        copyPendingDiagnosticButton_->setEnabled(hasPendingSelected);
    if (exportSingleFailedSqlButton_)
        exportSingleFailedSqlButton_->setEnabled(!locked && hasPendingSelected);
    aiFixPendingButton_->setEnabled(editable && hasPendingSelected);
    retrySingleButton_->setEnabled(editable && hasPendingSelected && hasEndpoints);
    runVerifyButton_->setEnabled(editable && hasEndpoints);
    const bool hasVerifyDiffs = !lastReport_.verification.sampledDiffs.isEmpty() ||
                                !lastReport_.verification.rowCounts.isEmpty() ||
                                !lastReport_.verification.routineChecks.isEmpty() ||
                                !lastReport_.verification.foreignKeyChecks.isEmpty();
    if (aiVerifyAttributionButton_)
        aiVerifyAttributionButton_->setEnabled(!locked && hasVerifyDiffs);
    jumpInvalidFixButton_->setEnabled(!locked && hasErrors);
    const bool hasSampleDiffs = !lastReport_.verification.sampledDiffs.isEmpty();
    const bool hasSampleSelected = verifySampleTable_ && verifySampleTable_->currentIndex().isValid();
    if (copySampleDiffButton_)
        copySampleDiffButton_->setEnabled(hasSampleSelected && verifySampleDetailView_ && !verifySampleDetailView_->toPlainText().trimmed().isEmpty());
    if (exportSingleSampleDiffButton_)
        exportSingleSampleDiffButton_->setEnabled(!locked && hasSampleDiffs && hasSampleSelected);
    if (exportAllSampleDiffButton_)
        exportAllSampleDiffButton_->setEnabled(!locked && hasSampleDiffs);
    if (reportJumpErrorButton_) {
        const auto repIdx = reportTableView_ ? reportTableView_->currentIndex() : QModelIndex{};
        const auto *repObj = (repIdx.isValid() && reportModel_) ? reportModel_->objectAtVisibleRow(repIdx.row()) : nullptr;
        const bool canJumpReportErr = !locked && repObj &&
                                      (repObj->status == QLatin1String("failed") ||
                                       repObj->status == QLatin1String("warning"));
        reportJumpErrorButton_->setEnabled(canJumpReportErr);
        if (exportReportSingleErrorButton_)
            exportReportSingleErrorButton_->setEnabled(canJumpReportErr);
        if (reportResolveWarningButton_) {
            reportResolveWarningButton_->setEnabled(!locked && editable && repObj &&
                                                    repObj->status == QLatin1String("warning"));
        }
    }
    if (copyReportDiagnosticButton_) {
        const auto repIdx = reportTableView_ ? reportTableView_->currentIndex() : QModelIndex{};
        copyReportDiagnosticButton_->setEnabled(repIdx.isValid());
    }
    if (generateAiReportButton_)
        generateAiReportButton_->setEnabled(!locked && !lastReport_.objects.isEmpty());
    exportReportPdfButton_->setEnabled(!locked && !lastReport_.objects.isEmpty());
    if (exportReportDocxButton_)
        exportReportDocxButton_->setEnabled(!locked && !lastReport_.objects.isEmpty());
    exportReportCsvButton_->setEnabled(!locked && !lastReport_.objects.isEmpty());
    if (openSummaryReportButton_)
        openSummaryReportButton_->setEnabled(!lastReport_.objects.isEmpty());
    if (reportDashboard_)
        reportDashboard_->setExportActionsEnabled(!locked && !lastReport_.objects.isEmpty());
}

// ============================================================================
// Task Center, Persistence & Options Helpers
// ============================================================================
QString DataTransferPane::workspaceDataDirectory() const {
    return dataDirectory_.trimmed().isEmpty()
               ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
               : dataDirectory_.trimmed();
}

QString DataTransferPane::taskDirectory() const {
    return QDir(workspaceDataDirectory()).filePath(QStringLiteral("migration-tasks"));
}

bool DataTransferPane::isTaskArchived() const {
    return currentTask_.status == quesail::MigrationTaskStatus::Archived;
}

void DataTransferPane::updateTaskStatusBadge() {
    if (taskTitleLabel_) {
        const QString title = currentTask_.title.trimmed().isEmpty()
                                  ? currentTask_.taskId
                                  : currentTask_.title.trimmed();
        taskTitleLabel_->setText(title);
    }
    if (!taskStatusBadge_)
        return;
    applyBadgeStyle(taskStatusBadge_,
                    quesail::migrationTaskStatusLabel(currentTask_.status),
                    taskStatusBadgeKind(currentTask_.status));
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

bool DataTransferPane::currentCaseSensitiveMatchingFromUi() const {
    return caseSensitiveCheck_ && caseSensitiveCheck_->isChecked();
}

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
    if (busy_ || externalBusy_ || question.trimmed().isEmpty())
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
        quesail::MigrationLlmInvoker invoker;
        if (remoteReq)
            invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
        quesail::answerMigrationTaskQuestion(
            *memPtr, dir, planCopy, &reportCopy, stage, activeKey, question, invoker);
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
    if (busy_ || externalBusy_ || isTaskArchived())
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
        quesail::MigrationLlmInvoker invoker;
        if (remoteReq)
            invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
        *advicePtr = quesail::analyzeMigrationAssessmentWithAi(
            *memPtr, dir, srcPortrait, tgtPortrait, checks, lenPol, execOpts, invoker);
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
    if (busy_ || externalBusy_ || isTaskArchived() || !lastAiAssessAdvice_.has_value())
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
    if (busy_ || externalBusy_)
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
        quesail::MigrationLlmInvoker invoker;
        if (remoteReq)
            invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
        *outPtr = quesail::analyzeMigrationVerificationDiffsWithAi(*memPtr, dir, planCopy, verCopy, invoker);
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
    if (!lastReport_.aiHealthSummary.trimmed().isEmpty() || lastReport_.objects.isEmpty())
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
    if (busy_ || externalBusy_ || lastReport_.objects.isEmpty())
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
        quesail::MigrationLlmInvoker invoker;
        if (remoteReq)
            invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
        *sumPtr = quesail::generateMigrationReportAiSummary(*memPtr, dir, repCopy, analysisCopy, invoker);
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
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    QVector<quesail::MigrationErrorRecord> unresolved;
    for (const auto &e : lastReport_.errors) {
        if (!e.resolvedManually)
            unresolved.push_back(e);
    }
    if (unresolved.isEmpty())
        return;

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = authenticateProfile(currentProfileId(Side::Target));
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

    auto *thread = QThread::create([this, guarded, memPtr, dir, planPtr, kbCopy, maOpts, srcKind, srcVer,
                                    dstProfile = *dstOpt, dstKind, dstVer, targetSchema,
                                    conflict, unresolved, remoteReq, maSummaryPtr, healedResultsPtr, resultsMutex, cancel] {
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

        auto progressCb = [this, guarded](const quesail::MigrationAutoHealEvent &ev) {
            QMetaObject::invokeMethod(
                this,
                [guarded, ev] {
                    if (!guarded || !guarded->copilotPanel_)
                        return;
                    guarded->copilotPanel_->appendActivityLine(
                        QStringLiteral("[%1] %2: %3").arg(ev.status, ev.objectKey, ev.detail));
                },
                Qt::QueuedConnection);
        };

        *maSummaryPtr = quesail::runMultiAgentParallelRepair(
            *memPtr, dir, *planPtr, srcKind, srcVer, dstKind, dstVer,
            unresolved, executor, maOpts, invoker, toolInvoker, &kbCopy, progressCb, cancel);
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
    if (busy_ || externalBusy_ || isTaskArchived() || activePreviewObjectKey_.trimmed().isEmpty())
        return;

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = authenticateProfile(currentProfileId(Side::Target));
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
    if (busy_ || externalBusy_ || isTaskArchived())
        return;

    const auto srcOpt = lastSourceProfile_ ? lastSourceProfile_ : findProfile(currentProfileId(Side::Source));
    const auto dstOpt = authenticateProfile(currentProfileId(Side::Target));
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

    auto *thread = QThread::create([this, guarded, memPtr, dir, planPtr, kbCopy, maOpts,
                                    srcProfile = *srcOpt, dstProfile = *dstOpt, srcVer, dstVer,
                                    remoteReq, outPtr, cancel] {
        const auto invoker = quesail::makeBlockingRemoteAiInvoker(*remoteReq, 45000);
        const auto toolInvoker = quesail::makeBlockingRemoteToolAiInvoker(*remoteReq, 45000);
        auto progressCb = [this, guarded](const quesail::MigrationAutoHealEvent &ev) {
            QMetaObject::invokeMethod(
                this,
                [guarded, ev] {
                    if (guarded && guarded->copilotPanel_) {
                        guarded->copilotPanel_->appendActivityLine(
                            QStringLiteral("[%1] %2: %3").arg(ev.status, ev.objectKey, ev.detail));
                    }
                },
                Qt::QueuedConnection);
        };
        *outPtr = quesail::preConvertManualObjectsWithAi(
            *memPtr, dir, *planPtr, srcProfile.driver, srcVer, dstProfile.driver, dstVer,
            maOpts, invoker, toolInvoker, &kbCopy, progressCb, cancel);
        quesail::applyIdentifierCaseAndSchemaPolicy(
            srcProfile, dstProfile, *planPtr, planPtr->identifierCasePolicy, planPtr->caseSensitiveMatching);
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

void DataTransferPane::showTaskList() {
    if (!busy_ && rootStack_ && rootStack_->currentWidget() == taskDetailPage_ &&
        !currentTask_.taskId.trimmed().isEmpty()) {
        const bool hasTaskFile = QFileInfo::exists(QDir(taskDirectory()).filePath(currentTask_.taskId + QStringLiteral(".json")));
        if (hasTaskFile || currentTask_.status != quesail::MigrationTaskStatus::Pending || !lastReport_.objects.isEmpty()) {
            syncCurrentTaskSnapshot();
            persistCurrentTask();
        }
    }
    refreshTaskListTable();
    if (rootStack_ && taskListPage_)
        rootStack_->setCurrentWidget(taskListPage_);
    updateActionStates();
}

void DataTransferPane::openTaskDetailById(const QString &taskId) {
    const QString cleanId = taskId.trimmed();
    if (!cleanId.isEmpty() && cleanId != currentTask_.taskId) {
        quesail::MigrationTaskRecord loaded;
        if (quesail::loadMigrationTask(taskDirectory(), cleanId, loaded))
            loadTaskRecordIntoUi(loaded);
    }
    if (rootStack_ && taskDetailPage_)
        rootStack_->setCurrentWidget(taskDetailPage_);
    updateTaskStatusBadge();
    updateActionStates();
}

bool DataTransferPane::isShowingTaskList() const {
    return rootStack_ && taskListPage_ && rootStack_->currentWidget() == taskListPage_;
}

void DataTransferPane::refreshTaskListTable() {
    savedTasks_ = quesail::listMigrationTasks(taskDirectory());
    if (!taskListModel_)
        return;
    const QString prevSelected = selectedListTaskId();
    taskListModel_->setTasks(savedTasks_);
    if (taskListTableView_) {
        const int row = prevSelected.isEmpty() ? (taskListModel_->rowCount() > 0 ? 0 : -1)
                                               : taskListModel_->rowForTaskId(prevSelected);
        if (row >= 0)
            taskListTableView_->selectRow(row);
    }
}

QString DataTransferPane::selectedListTaskId() const {
    if (!taskListTableView_ || !taskListModel_)
        return {};
    const QModelIndex idx = taskListTableView_->currentIndex();
    const auto *task = idx.isValid() ? taskListModel_->taskAtRow(idx.row()) : nullptr;
    return task ? task->taskId : QString{};
}

QStringList DataTransferPane::selectedListTaskIds() const {
    QStringList ids;
    if (!taskListModel_)
        return ids;
    ids = taskListModel_->checkedVisibleTaskIds();
    if (!ids.isEmpty())
        return ids;
    QSet<QString> seen;
    if (taskListTableView_ && taskListTableView_->selectionModel()) {
        const auto rows = taskListTableView_->selectionModel()->selectedRows();
        for (const QModelIndex &rIdx : rows) {
            const auto *task = taskListModel_->taskAtRow(rIdx.row());
            if (task && !task->taskId.trimmed().isEmpty() && !seen.contains(task->taskId)) {
                seen.insert(task->taskId);
                ids.append(task->taskId);
            }
        }
    }
    if (ids.isEmpty()) {
        const QString single = selectedListTaskId();
        if (!single.isEmpty())
            ids.append(single);
    }
    return ids;
}

void DataTransferPane::setAllVisibleTasksChecked(bool checked) {
    if (!taskListModel_)
        return;
    taskListModel_->setAllVisibleChecked(checked);
    if (!checked && taskListTableView_ && taskListTableView_->selectionModel())
        taskListTableView_->selectionModel()->clearSelection();
    updateActionStates();
}

QString DataTransferPane::createTaskWithTitle(const QString &title,
                                              const QString &sourceProfileId,
                                              const QString &targetProfileId,
                                              QString *errorOut) {
    const QString cleanTitle = title.trimmed();
    if (cleanTitle.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("任务名称不能为空");
        return {};
    }
    if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), cleanTitle)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(cleanTitle);
        return {};
    }
    savedTasks_ = quesail::listMigrationTasks(taskDirectory());
    quesail::MigrationTaskRecord fresh;
    fresh.taskId = generateUniqueTaskId(savedTasks_);
    fresh.title = cleanTitle;
    fresh.status = quesail::MigrationTaskStatus::Pending;
    fresh.steps = quesail::defaultMigrationTaskSteps();
    fresh.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    fresh.updatedAt = fresh.createdAt;
    if (const auto srcOpt = findProfile(sourceProfileId)) {
        fresh.sourceProfileId = srcOpt->id;
        fresh.sourceName = srcOpt->name.isEmpty() ? srcOpt->database : srcOpt->name;
        fresh.sourceDriver = srcOpt->driver;
    }
    if (const auto dstOpt = findProfile(targetProfileId)) {
        fresh.targetProfileId = dstOpt->id;
        fresh.targetName = dstOpt->name.isEmpty() ? dstOpt->database : dstOpt->name;
        fresh.targetDriver = dstOpt->driver;
    }
    QString err;
    if (!quesail::saveMigrationTask(taskDirectory(), fresh, &err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    loadTaskRecordIntoUi(fresh);
    refreshTaskListTable();
    openTaskDetailById(fresh.taskId);
    setCurrentPageIndex(PageConnectAssess);
    return fresh.taskId;
}

bool DataTransferPane::renameTaskTitle(const QString &taskId, const QString &newTitle, QString *errorOut) {
    const QString cleanId = taskId.trimmed();
    const QString cleanTitle = newTitle.trimmed();
    if (cleanId.isEmpty() || cleanTitle.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("任务名称不能为空");
        return false;
    }
    if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), cleanTitle, cleanId)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(cleanTitle);
        return false;
    }
    quesail::MigrationTaskRecord rec;
    if (quesail::loadMigrationTask(taskDirectory(), cleanId, rec)) {
        rec.title = cleanTitle;
        rec.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        QString err;
        if (!quesail::saveMigrationTask(taskDirectory(), rec, &err)) {
            if (errorOut)
                *errorOut = err;
            return false;
        }
    }
    if (currentTask_.taskId == cleanId) {
        currentTask_.title = cleanTitle;
        if (!rec.taskId.isEmpty())
            currentTask_.updatedAt = rec.updatedAt;
        updateTaskStatusBadge();
    }
    refreshTaskSelector();
    refreshTaskListTable();
    return true;
}

bool DataTransferPane::deleteTaskById(const QString &taskId, QString *errorOut) {
    return deleteTasksByIds({taskId}, errorOut) == 1;
}

int DataTransferPane::deleteTasksByIds(const QStringList &taskIds, QString *errorOut) {
    QStringList uniqueIds;
    QSet<QString> seen;
    for (const QString &raw : taskIds) {
        const QString clean = raw.trimmed();
        if (!clean.isEmpty() && !seen.contains(clean)) {
            seen.insert(clean);
            uniqueIds.append(clean);
        }
    }
    if (uniqueIds.isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("未选择任务");
        return 0;
    }

    int deletedCount = 0;
    QStringList failedIds;
    bool deletedCurrent = false;
    for (const QString &cleanId : uniqueIds) {
        if (quesail::deleteMigrationTask(taskDirectory(), cleanId)) {
            ++deletedCount;
            if (currentTask_.taskId == cleanId)
                deletedCurrent = true;
            const QString ckptPath = QDir(checkpointDirectory()).filePath(cleanId + QStringLiteral(".json"));
            if (QFileInfo::exists(ckptPath))
                QFile::remove(ckptPath);
        } else {
            failedIds.append(cleanId);
        }
    }

    if (!failedIds.isEmpty() && errorOut)
        *errorOut = quesail::trText(QStringLiteral("部分任务删除失败：%1")).arg(failedIds.join(QStringLiteral(", ")));

    if (taskListModel_)
        taskListModel_->clearChecked();
    refreshTaskListTable();
    if (deletedCurrent) {
        savedTasks_ = quesail::listMigrationTasks(taskDirectory());
        if (!savedTasks_.isEmpty()) {
            loadTaskRecordIntoUi(savedTasks_.first());
        } else {
            quesail::MigrationTaskRecord blank;
            blank.taskId = generateUniqueTaskId(savedTasks_);
            blank.title = quesail::generateUniqueMigrationTaskTitle(taskDirectory());
            blank.status = quesail::MigrationTaskStatus::Pending;
            blank.steps = quesail::defaultMigrationTaskSteps();
            blank.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            loadTaskRecordIntoUi(blank);
        }
    } else {
        refreshTaskSelector();
    }
    updateActionStates();
    return deletedCount;
}

void DataTransferPane::promptCreateTaskDialog() {
    if (busy_ || externalBusy_)
        return;
    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("新建迁移任务"));
    auto *vbox = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;

    auto *nameInput = new quesail::ui::TextInput(&dlg);
    nameInput->setObjectName(QStringLiteral("transferDialogTaskName"));
    nameInput->setText(quesail::generateUniqueMigrationTaskTitle(taskDirectory()));
    nameInput->selectAll();

    auto *srcCombo = new quesail::ui::Select(&dlg);
    srcCombo->addItem(QStringLiteral("稍后选择"), QString{});
    auto *dstCombo = new quesail::ui::Select(&dlg);
    dstCombo->addItem(QStringLiteral("稍后选择"), QString{});
    if (profiles_) {
        for (const auto &p : *profiles_) {
            const QString label = QStringLiteral("%1 (%2)").arg(p.name, quesail::databaseKindName(p.driver));
            srcCombo->addItem(label, p.id);
            if (!p.readOnly)
                dstCombo->addItem(label, p.id);
        }
    }

    form->addRow(QStringLiteral("任务名称"), nameInput);
    form->addRow(QStringLiteral("源数据库连接"), srcCombo);
    form->addRow(QStringLiteral("目标数据库连接"), dstCombo);
    vbox->addLayout(form);

    auto *errLbl = new QLabel(&dlg);
    errLbl->setObjectName(QStringLiteral("muted"));
    errLbl->setStyleSheet(QStringLiteral("color:#b91c1c;"));
    errLbl->hide();
    vbox->addWidget(errLbl);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("创建任务"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    vbox->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        const QString title = nameInput->text().trimmed();
        if (title.isEmpty()) {
            errLbl->setText(QStringLiteral("请输入任务名称"));
            errLbl->show();
            return;
        }
        if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), title)) {
            errLbl->setText(quesail::trText(QStringLiteral("任务名称「%1」已存在，请更换其他名称")).arg(title));
            errLbl->show();
            return;
        }
        dlg.accept();
    });

    if (dlg.exec() != QDialog::Accepted)
        return;

    QString err;
    if (createTaskWithTitle(nameInput->text().trimmed(),
                            srcCombo->currentData().toString(),
                            dstCombo->currentData().toString(),
                            &err).isEmpty() && !err.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("新建任务失败"), err);
    }
}

void DataTransferPane::promptEditSelectedTaskDialog() {
    if (busy_ || externalBusy_)
        return;
    const QString taskId = selectedListTaskId();
    if (taskId.isEmpty())
        return;
    quesail::MigrationTaskRecord rec;
    if (!quesail::loadMigrationTask(taskDirectory(), taskId, rec))
        return;

    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("修改迁移任务"));
    auto *vbox = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;

    auto *nameInput = new quesail::ui::TextInput(&dlg);
    nameInput->setObjectName(QStringLiteral("transferDialogEditTaskName"));
    nameInput->setText(rec.title.trimmed().isEmpty() ? rec.taskId : rec.title.trimmed());
    nameInput->selectAll();
    form->addRow(QStringLiteral("任务名称"), nameInput);
    vbox->addLayout(form);

    auto *errLbl = new QLabel(&dlg);
    errLbl->setStyleSheet(QStringLiteral("color:#b91c1c;"));
    errLbl->hide();
    vbox->addWidget(errLbl);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("保存修改"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    vbox->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        const QString title = nameInput->text().trimmed();
        if (title.isEmpty()) {
            errLbl->setText(QStringLiteral("任务名称不能为空"));
            errLbl->show();
            return;
        }
        if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), title, rec.taskId)) {
            errLbl->setText(quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(title));
            errLbl->show();
            return;
        }
        dlg.accept();
    });

    if (dlg.exec() != QDialog::Accepted)
        return;

    QString err;
    if (!renameTaskTitle(rec.taskId, nameInput->text().trimmed(), &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("修改任务失败"), err);
    }
}

void DataTransferPane::deleteSelectedTaskFromList() {
    if (busy_ || externalBusy_)
        return;
    const QStringList taskIds = selectedListTaskIds();
    if (taskIds.isEmpty())
        return;

    QString confirmMsg;
    if (taskIds.size() == 1) {
        quesail::MigrationTaskRecord rec;
        const QString label = quesail::loadMigrationTask(taskDirectory(), taskIds.first(), rec) &&
                                      !rec.title.trimmed().isEmpty()
                                  ? rec.title.trimmed()
                                  : taskIds.first();
        confirmMsg = quesail::trText(QStringLiteral("确定删除迁移任务「%1」吗？该任务的持久化配置与结果报告将被移除。")).arg(label);
    } else {
        QStringList previewTitles;
        for (int i = 0; i < qMin(5, static_cast<int>(taskIds.size())); ++i) {
            quesail::MigrationTaskRecord rec;
            const QString label = quesail::loadMigrationTask(taskDirectory(), taskIds[i], rec) &&
                                          !rec.title.trimmed().isEmpty()
                                      ? rec.title.trimmed()
                                      : taskIds[i];
            previewTitles.append(QStringLiteral("· %1").arg(label));
        }
        if (taskIds.size() > 5)
            previewTitles.append(quesail::trText(QStringLiteral("等共 %1 个迁移任务")).arg(taskIds.size()));
        confirmMsg = quesail::trText(QStringLiteral("确定批量删除以下 %1 个迁移任务吗？相关持久化配置、断点与结果报告将被移除：\n%2"))
                         .arg(taskIds.size())
                         .arg(previewTitles.join(QLatin1Char('\n')));
    }

    const auto ans = quesail::ui::MessageDialog::question(
        this,
        QStringLiteral("删除迁移任务"),
        confirmMsg,
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;

    QString err;
    const int deleted = deleteTasksByIds(taskIds, &err);
    if (deleted < taskIds.size() && !err.isEmpty())
        quesail::ui::MessageDialog::warning(this, QStringLiteral("删除任务失败"), err);
}

void DataTransferPane::openSelectedTaskFromList() {
    const QString taskId = selectedListTaskId();
    if (!taskId.isEmpty())
        openTaskDetailById(taskId);
}

void DataTransferPane::promptRenameCurrentTask() {
    if (busy_ || externalBusy_ || isTaskArchived() || currentTask_.taskId.isEmpty())
        return;
    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("修改任务名称"));
    auto *vbox = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;

    auto *nameInput = new quesail::ui::TextInput(&dlg);
    nameInput->setText(currentTask_.title.trimmed().isEmpty() ? currentTask_.taskId : currentTask_.title.trimmed());
    nameInput->selectAll();
    form->addRow(QStringLiteral("任务名称"), nameInput);
    vbox->addLayout(form);

    auto *errLbl = new QLabel(&dlg);
    errLbl->setStyleSheet(QStringLiteral("color:#b91c1c;"));
    errLbl->hide();
    vbox->addWidget(errLbl);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    vbox->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
        const QString title = nameInput->text().trimmed();
        if (title.isEmpty()) {
            errLbl->setText(QStringLiteral("任务名称不能为空"));
            errLbl->show();
            return;
        }
        if (!quesail::isMigrationTaskTitleAvailable(taskDirectory(), title, currentTask_.taskId)) {
            errLbl->setText(quesail::trText(QStringLiteral("任务名称「%1」已存在，请使用其他名称")).arg(title));
            errLbl->show();
            return;
        }
        dlg.accept();
    });

    if (dlg.exec() != QDialog::Accepted)
        return;

    QString err;
    if (!renameTaskTitle(currentTask_.taskId, nameInput->text().trimmed(), &err))
        quesail::ui::MessageDialog::warning(this, QStringLiteral("重命名失败"), err);
}

void DataTransferPane::refreshTaskSelector() {
    if (!taskSelect_)
        return;
    savedTasks_ = quesail::listMigrationTasks(taskDirectory());
    QSignalBlocker b(taskSelect_);
    taskSelect_->clear();

    auto formatTaskLabel = [](const quesail::MigrationTaskRecord &t) {
        const QString statusLbl = quesail::migrationTaskStatusLabel(t.status);
        const QString head = t.title.trimmed().isEmpty() ? t.taskId : t.title.trimmed();
        return QStringLiteral("%1 (%2) [%3]").arg(head, t.taskId, statusLbl);
    };

    bool activeInSaved = false;
    for (const auto &t : savedTasks_) {
        if (t.taskId == currentTask_.taskId) {
            activeInSaved = true;
            break;
        }
    }
    if (!activeInSaved && !currentTask_.taskId.isEmpty())
        taskSelect_->addItem(formatTaskLabel(currentTask_), currentTask_.taskId);

    for (const auto &t : savedTasks_)
        taskSelect_->addItem(formatTaskLabel(t), t.taskId);

    const int idx = taskSelect_->findData(currentTask_.taskId);
    if (idx >= 0)
        taskSelect_->setCurrentIndex(idx);
}

void DataTransferPane::onTaskSelected(int index) {
    if (!taskSelect_ || index < 0 || busy_ || externalBusy_)
        return;
    const QString taskId = taskSelect_->itemData(index).toString().trimmed();
    if (taskId.isEmpty() || taskId == currentTask_.taskId)
        return;

    quesail::MigrationTaskRecord loaded;
    if (!quesail::loadMigrationTask(taskDirectory(), taskId, loaded))
        return;
    loadTaskRecordIntoUi(loaded);
}

void DataTransferPane::createNewTask() {
    if (busy_ || externalBusy_)
        return;
    const QString title = quesail::generateUniqueMigrationTaskTitle(taskDirectory());
    createTaskWithTitle(title);
}

void DataTransferPane::loadTaskRecordIntoUi(const quesail::MigrationTaskRecord &record) {
    currentTask_ = record;
    if (currentTask_.steps.isEmpty())
        currentTask_.steps = quesail::defaultMigrationTaskSteps();

    if (!record.sourceProfileId.isEmpty() && sourceConnSelect_->findData(record.sourceProfileId) >= 0) {
        const QString firstSchema = record.sourceSchemas.isEmpty() ? QString{} : record.sourceSchemas.first();
        setSourceSelection(record.sourceProfileId, firstSchema);
        checkedSourceSchemas_.clear();
        for (const QString &s : record.sourceSchemas) {
            if (s.trimmed().isEmpty())
                continue;
            checkedSourceSchemas_.insert(s);
            if (sourceSchemaSelect_->findData(s) < 0) {
                QSignalBlocker b(sourceSchemaSelect_);
                sourceSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), s, s);
            }
        }
        rebuildMultiSchemaMenu();
        syncMultiSchemaButtonLabel();
    }
    if (!record.targetProfileId.isEmpty() && targetConnSelect_->findData(record.targetProfileId) >= 0) {
        QSignalBlocker b1(targetConnSelect_);
        targetConnSelect_->setCurrentIndex(targetConnSelect_->findData(record.targetProfileId));
        customTargetSchema_ = record.targetSchema;
        QSignalBlocker b2(targetSchemaSelect_);
        targetSchemaSelect_->clear();
        if (!record.targetSchema.isEmpty()) {
            targetSchemaSelect_->addItem(quesail::ui::objectIcon(QStringLiteral("schema")),
                                         record.targetSchema, record.targetSchema);
        }
        if (record.targetPortrait.databaseKind != quesail::DatabaseKind::Unknown) {
            applyBadgeStyle(targetStatusBadge_,
                            record.targetPortrait.exists ? QStringLiteral("已存在") : QStringLiteral("将自动创建"),
                            record.targetPortrait.exists ? QStringLiteral("success") : QStringLiteral("warning"));
        }
    }

    currentPortrait_ = record.sourcePortrait;
    currentTargetPortrait_ = record.targetPortrait;
    if (currentPortrait_.databaseKind != quesail::DatabaseKind::Unknown) {
        const auto targetKind = record.targetDriver != quesail::DatabaseKind::Unknown
                                    ? record.targetDriver
                                    : currentPortrait_.databaseKind;
        currentStrategy_ = quesail::generateMigrationStrategy(currentPortrait_, targetKind);
    } else {
        currentStrategy_ = {};
    }
    currentPreChecks_ = record.preChecks;
    preCheckModel_->refresh();
    preCheckDetailText_->setPlainText(!currentPreChecks_.isEmpty() ? currentPreChecks_.first().detail : QString{});

    if (indexOverheadSpin_) {
        QSignalBlocker b(indexOverheadSpin_);
        const double factor = record.targetPortrait.databaseKind != quesail::DatabaseKind::Unknown
                                  ? record.targetPortrait.indexOverheadFactor
                                  : record.options.indexOverheadFactor;
        indexOverheadSpin_->setValue(qBound(1.0, factor > 0.0 ? factor : 1.3, 3.0));
    }

    if (lengthMultiplierSelect_) {
        QSignalBlocker b(lengthMultiplierSelect_);
        int bestIdx = 0;
        double bestDiff = 999.0;
        for (int i = 0; i < lengthMultiplierSelect_->count(); ++i) {
            const double diff = std::abs(lengthMultiplierSelect_->itemData(i).toDouble() -
                                         record.lengthPolicy.charLengthMultiplier);
            if (diff < bestDiff) {
                bestDiff = diff;
                bestIdx = i;
            }
        }
        lengthMultiplierSelect_->setCurrentIndex(bestIdx);
    }
    if (promoteOverLimitCheck_)
        promoteOverLimitCheck_->setChecked(record.lengthPolicy.promoteOverLimitToText);
    if (widenCharToVarcharCheck_)
        widenCharToVarcharCheck_->setChecked(record.lengthPolicy.widenCharToVarchar);
    if (identifierCaseSelect_) {
        QSignalBlocker b(identifierCaseSelect_);
        const int caseIdx = identifierCaseSelect_->findData(static_cast<int>(record.options.identifierCasePolicy));
        identifierCaseSelect_->setCurrentIndex(caseIdx >= 0 ? caseIdx : 0);
    }
    if (caseSensitiveCheck_) {
        QSignalBlocker b(caseSensitiveCheck_);
        caseSensitiveCheck_->setChecked(record.options.caseSensitiveMatching);
    }
    if (splitConstraintsCheck_)
        splitConstraintsCheck_->setChecked(record.options.splitTableConstraints);
    if (disableTriggersCheck_)
        disableTriggersCheck_->setChecked(record.options.disableTriggersDuringDataLoad);

    if (batchSizeInput_)
        batchSizeInput_->setValue(qBound(100, record.options.batchSize, 50000));
    if (workerThreadsInput_)
        workerThreadsInput_->setValue(qBound(1, record.options.workerThreads, 16));
    if (chunkTxCheck_)
        chunkTxCheck_->setChecked(record.options.transactionPerChunk);
    if (continueOnErrorCheck_)
        continueOnErrorCheck_->setChecked(record.options.continueOnError);
    if (rateRowsInput_)
        rateRowsInput_->setValue(qBound(0, static_cast<int>(record.options.maxRowsPerSecond), 1000000));
    if (rateMbInput_)
        rateMbInput_->setValue(qBound(0, static_cast<int>(record.options.maxBytesPerSecond / (1024 * 1024)), 2048));
    if (sampleVerifyRowsInput_)
        sampleVerifyRowsInput_->setValue(qBound(0, record.options.sampleVerifyRows, 500));
    if (webhookUrlInput_)
        webhookUrlInput_->setText(record.options.notifyWebhookUrl);
    if (notifyCompleteCheck_)
        notifyCompleteCheck_->setChecked(record.options.notifyOnComplete);
    if (notifyFailureCheck_)
        notifyFailureCheck_->setChecked(record.options.notifyOnFailure);
    if (notifyPauseCheck_)
        notifyPauseCheck_->setChecked(record.options.notifyOnPause);

    currentPlan_ = quesail::MigrationTaskPlan{};
    currentPlan_.taskId = record.taskId;
    currentPlan_.identifierCasePolicy = record.options.identifierCasePolicy;
    currentPlan_.caseSensitiveMatching = record.options.caseSensitiveMatching;
    currentCheckpoint_ = quesail::MigrationCheckpoint{};
    activePreviewObjectKey_.clear();
    lastAiAssessAdvice_.reset();
    clearAiSuggestions();
    objectModel_->setPlan(&currentPlan_);
    rebuildObjectTree();
    applyObjectFilters();
    refreshPreviewObjectList();
    refreshRemigrateTableSelector();

    if (liveObjectModel_) {
        liveObjectModel_->setAllObjects(record.report.objects);
        applyLiveObjectFilters();
        updateLiveProgressTabTitle(record.report.objects.size());
    }
    if (execBottomTabs_)
        execBottomTabs_->setCurrentIndex(0);

    currentTaskLogs_ = record.logs;
    refreshFilteredLogs();

    refreshPortraitView();
    refreshTargetPortraitView();
    populateResultViews(record.report);
    loadOrInitTaskMemory();
    syncCopilotSummary();
    refreshTaskSelector();
    updateTaskStatusBadge();
    updateActionStates();
}

void DataTransferPane::confirmCurrentTask() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;
    currentTask_.status = quesail::MigrationTaskStatus::Confirmed;
    syncCurrentTaskSnapshot();
    persistCurrentTask();
    refreshTaskSelector();
    updateTaskStatusBadge();
    updateActionStates();
}

void DataTransferPane::archiveCurrentTask() {
    if (busy_ || externalBusy_ || isTaskArchived())
        return;
    const auto ans = quesail::ui::MessageDialog::question(
        this,
        QStringLiteral("归档迁移任务"),
        quesail::trText(QStringLiteral("归档后任务将锁定为只读状态（仅支持查看画像、校验结果、日志与导出报告）。确定归档任务「%1」吗？"))
            .arg(currentTask_.taskId),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes)
        return;

    syncCurrentTaskSnapshot();
    QString err;
    if (!quesail::saveMigrationTask(taskDirectory(), currentTask_, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("归档任务失败"), err);
        return;
    }
    if (!quesail::archiveMigrationTask(taskDirectory(), currentTask_.taskId, &err)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("归档任务失败"), err);
        return;
    }
    quesail::MigrationTaskRecord reloaded;
    if (quesail::loadMigrationTask(taskDirectory(), currentTask_.taskId, reloaded))
        currentTask_ = reloaded;
    else
        currentTask_.status = quesail::MigrationTaskStatus::Archived;

    currentMemory_.archivedReadOnly = true;
    saveCurrentTaskMemory();
    syncCopilotSummary();
    refreshTaskSelector();
    updateTaskStatusBadge();
    updateActionStates();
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
    return plan;
}

void DataTransferPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        if (portraitTableModel_ && portraitFilterSelect_)
            refreshPortraitView();
        for (auto *view : findChildren<QAbstractItemView *>()) {
            if (!view)
                continue;
            if (auto *tv = qobject_cast<QTableView *>(view); tv && tv->horizontalHeader() && tv->horizontalHeader()->viewport())
                tv->horizontalHeader()->viewport()->update();
            if (view->viewport())
                view->viewport()->update();
        }
    }
}
